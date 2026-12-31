# PC エージェント プロトコル仕様 (v1)

本体（ESP32-P4 / Loupedeck）と PC 常駐エージェント（`pc-agent/`）の間の通信仕様です。
Issue: #23（epic）/ #24（本仕様）/ #25（エージェント）/ #35（表示の書き換え）。

実装の正は次の 2 つで、本書はそれと一致させています。ずれた場合はコードとテストを正とし、本書を直します。

- `pc-agent/crates/ldp-protocol`（エンベロープ、正規化バイト列、HMAC、リプレイ対策、`ui`）
- `pc-agent/crates/ldp-agent`（サーバー、ペアリング、コマンド実行）

フィールド名・コマンド名・エラーコードは英語、説明は日本語で書きます。

## 1. 転送路

| 項目 | 値 |
|---|---|
| トランスポート | WebSocket（テキストフレームのみ、JSON） |
| 役割 | エージェント = サーバー、本体 = クライアント |
| 既定ポート | `47800`（`listen` で変更可） |
| 暗号化 | なし（v1）。LAN 内利用を前提に、各メッセージを HMAC で認証する。TLS は将来検討 |
| 待ち受け範囲 | 既定で LAN のみ。接続元が loopback / RFC 1918 / link-local / IPv6 ULA 以外なら接続を受け付けない（`allow_non_lan = true` で解除） |
| 最大メッセージ長 | **4096 バイト**（UTF-8 の JSON 文字列長）。超過は `MSG_TOO_LARGE` |
| 同時接続数 | 全体で 16、接続元 IP ごとに 4、デバイス（`dev`）ごとに 2。超過分は切断（デバイスごとの超過は `hello` / `pair_confirm` に `RATE_LIMITED` を返して切断） |
| 認証前のタイムアウト | 接続から 10 秒以内に認証（§2.3 の `hello`、またはペアリングの `pair_confirm`）を完了すること。`pair` が成功した時点で、期限を 1 回だけ「その時点から 30 秒」に延ばす。認証前はメッセージを受けても期限を延ばさない |
| 無通信タイムアウト | 認証後は 300 秒（メッセージを受けるたびに延長） |
| 認証前の不正メッセージ | 認証が済む前にエラー応答を 3 回返した接続は切断する（形式不正・`UNAUTHENTICATED`・`RATE_LIMITED` などを区別しない） |

バイナリフレームは受け付けません（`BAD_REQUEST` を返して切断します）。

**`Origin` ヘッダ**: 本体（ESP32）は WebSocket のハンドシェイクで `Origin` を送りません。エージェントは `Origin` ヘッダが付いたハンドシェイクを **HTTP 403 で拒否**します（ブラウザ上のページから `ws://` で接続させないため）。本体は `Origin` を付けてはいけません。

### 1.1 検出（mDNS）

エージェントは次のサービスを告知します。

- サービス種別: `_ldpagent._tcp`
- ポート: 待ち受けポート
- TXT レコード:

| key | 内容 |
|---|---|
| `ver` | プロトコルバージョン（`1`） |
| `id` | エージェント ID（初回起動時に生成する 16 桁 hex。mDNS ホスト名 `ldp-<id>.local.` にも使う） |
| `name` | 表示名（設定 `name`、空ならホスト名） |

## 2. ペアリング

トークン（32 バイト）は**回線に流しません**。本体とエージェントが X25519 の公開鍵を交換し、共有秘密と 6 桁コードから両側で導出します。

### 2.1 手順

1. ユーザーがエージェントで「ペアリングコードを表示」（トレイメニュー、または起動オプション `--pair`）を実行する。エージェントは **6 桁の数字コード**を表示し、ユーザーが本体に入力する。
2. 本体は X25519 の一時鍵ペア（秘密鍵 32 バイトの乱数 `sk_d`、公開鍵 `pk_d`）を作り、`pair` を送る。このメッセージだけは `mac` なしで受け付ける。

```json
{"v":1,"id":"p1","dev":"ld-1234","ts":1700000000000,"nonce":"<16B base64>",
 "cmd":"pair","args":{"code":"123456","name":"Loupedeck","pk":"<32B base64 = pk_d>"}}
```

3. コードが正しければ、エージェントは X25519 の一時鍵ペア（`sk_a` / `pk_a`）を作り、共有秘密 `shared = X25519(sk_a, pk_d)` からトークンを導出し、**トークンを含まない**レスポンスを返す。`shared` が全ゼロ（位数の小さい点）なら `BAD_REQUEST`。

```json
{"id":"p1","ok":true,"data":{"pk":"<32B base64 = pk_a>","confirm":"<32B base64>",
 "agent_id":"0123456789abcdef","name":"desk"}}
```

4. 本体は `shared = X25519(sk_d, pk_a)` から同じトークンを導出し、`confirm`（下記）を**定数時間で検証**する。一致しなければコードの誤り（または改ざん）なので、導出した値をすべて破棄して中止する。検証後は `sk_d` と `shared` を消去する。
5. 本体は、導出したトークンで署名した `pair_confirm` を**同じ接続で 30 秒以内**に送る。

```json
{"v":1,"id":"p2","dev":"ld-1234","ts":...,"nonce":"...","cmd":"pair_confirm",
 "args":{"confirm":"<32B base64 = confirm_device>"},"mac":"<§4 の MAC>"}
```

6. エージェントは、保留中のトークンで MAC を検証し（§5 の検査も行う）、`confirm` が期待値と一致したときだけ、トークンを永続化してペアリングを確定する。この `pair_confirm` が成功した接続は認証済みとなる（§2.3）。失敗したら保留を破棄して接続を切る。保留は 1 デバイスにつき 1 つ、30 秒で失効する。
7. 本体はトークンを保存する（本体側 NVS 等）。エージェントは OS のキーリング（Keychain / 資格情報マネージャー / Secret Service）に保存する。キーリングが使えない場合のみ、`tokens.json`（Unix では 0600）に退避する。

### 2.2 導出

```text
token      = HKDF-SHA256(ikm  = shared（32 バイト）,
                         salt = 6 桁コードの ASCII（6 バイト）,
                         info = "ldp-pair-v1" || dev（UTF-8、区切りなし）,
                         L    = 32)
transcript = lp("ldp-pair-v1") || lp(dev) || pk_d（32 バイトの生値） || pk_a（32 バイトの生値）
confirm_agent  = HMAC-SHA256(token, "confirm-agent"  || transcript)    （レスポンスの `confirm`）
confirm_device = HMAC-SHA256(token, "confirm-device" || transcript)    （`pair_confirm` の `args.confirm`）
```

- `"confirm-agent"` / `"confirm-device"` は ASCII の固定文字列で、長さ前置なしに `transcript` の前へ連結する。
- 公開鍵は X25519 の標準の 32 バイト（RFC 7748）。base64 は標準アルファベット、パディングあり。
- 鍵は 1 回のペアリングごとに作り捨てる（再利用しない）。

#### テストベクタ（ペアリング）

- `sk_d` = `11` × 32、`sk_a` = `22` × 32、code = `"123456"`、dev = `"dev-1"`
- `pk_d`（base64）: `e06Qm75//kTEZaIgA31gjuNYl9Me+XLwf3SJLLD3PxM=`
- `pk_a`（base64）: `D6poTtKIZ7l/Smot7l34zpdOdrcBjj8iocTPJnhXDyA=`
- `shared`（hex）: `9e004098efc091d4ec2663b4e9f5cfd4d7064571690b4bea97ab146ab9f35056`
- `token`（base64）: `G3LMBFdyLG3p2SaCft3ce+Rf9gDH7jaMmZ2/DCMFjKY=`（hex `1b72cc0457722c6de9d926827edddc7be45ff600c7ee368c999dbf0c23058ca6`）
- `transcript`（hex、実際は改行なし）:

```text
0000000b6c64702d706169722d7631000000056465762d317b4e909bbe7ffe44c465a220037d608e
e35897d31ef972f07f74892cb0f73f130faa684ed28867b97f4a6a2dee5df8ce974e76b7018e3f22
a1c4cf2678570f20
```

- `confirm_agent`（base64）: `ZSVhRRPfvtYGlaYiEvpxlIfsbu50jZaBaeb2JeyXY1c=`
- `confirm_device`（base64）: `BCxSPOGCyJwzKK7w5wxdDbMn6fiJq+frKGN1JvGf478=`

`ldp-protocol` の `pair::tests::test_vector_pairing` で検証されています（値は Python の `cryptography` と `hmac` で独立に生成）。

### 2.3 認証済みの接続（`hello`）

ペアリング済みの `dev` は、接続したらまず署名付きの `hello`（`args` なし）を送ります。ペアリング直後の接続は `pair_confirm` が `hello` を兼ねます。

- エージェントは、`hello`（または `pair_confirm`）の MAC・`ts`・nonce の検査（§5）を通った時点で、その接続を `dev` として認証済みにし、その **`nonce`（16 バイトの生値）を接続の `cnonce` として記録**する。応答は `ping` と同じ `data`（`name` / `id` / `ver`）。
- 認証済みになる前に、`hello` / `pair_confirm` / `pair` 以外のコマンドを受けたら `UNAUTHENTICATED`（認証前のエラーとして数える）。認証済みの接続では、`dev` が認証時と異なるメッセージを `UNAUTHENTICATED` で拒否する。
- エージェント → 本体のメッセージ（§8、§10）は、認証済みになった**後**にだけ送る。`cnonce` は、本体が自分で送った `hello`（または `pair_confirm`）の `nonce` と同じ値なので、本体は何も受け取らずに知っている。
- 本体は接続ごとに `cnonce` と「最後に受理した `n`」（初期値 0）を持つ。接続が切れたら両方を捨てる。
- 認証済みの接続で `pair` / `pair_confirm` を受けたら `BAD_REQUEST`（再ペアリングは新しい接続で行う）。

### 2.4 ペアリングコードの規則

- 有効期間 5 分、`pair` が成功すると失効する（1 回のみ）。
- 失敗の制限は 2 段。**接続元 IP ごとに 3 回**間違えると、その IP はコードの残り有効時間のあいだ拒否される（`PAIR_LOCKED`）。**窓全体で 20 回**間違えると、コードを再発行するまで全員（正しいコードでも）拒否する（`PAIR_LOCKED`）。再発行すると両方のカウンタがリセットされる。
- エージェントは、ロックがかかったことと失敗した接続元 IP を、ログとトレイに表示する（総当たりを受けていることにユーザーが気付けるようにする）。
- 失敗した `pair` では接続を切る。

### 2.5 この方式が守るもの・守らないもの

- **守る**: 受動的な盗聴。ペアリングの通信を記録されても、公開鍵と `confirm` からはトークンを復元できない（X25519 の秘密鍵なしに `shared` が得られず、6 桁コードの総当たりも成り立たない）。
- **守らない**: **能動的な中間者**。経路上で `pair` / レスポンスを書き換えられる相手は、両側と別々に鍵交換を行い、その後の署名付きメッセージの MAC を使って 6 桁コードを**オフラインで総当たり**できる。6 桁コードは強い秘密ではないため。これを防ぐには、コードを使う PAKE（SPAKE2 / CPace など）が必要で、将来の課題とする。ペアリングは信頼できる LAN で行うこと。
- ペアリング後の通信も平文（v1 は TLS なし）。内容は盗聴できるが、トークンがなければ改ざん・なりすましはできない。

未ペアリングの `dev` からの `pair` 以外のコマンドは、すべて `UNAUTHENTICATED` で拒否します。認証済みの接続では、認証失敗が（成功を挟まずに）3 回続くと切断します。認証に成功したメッセージで、その回数は 0 に戻ります。

## 3. エンベロープ（本体 → エージェント）

```json
{
  "v": 1,
  "dev": "ld-1234",
  "id": "msg-1",
  "ts": 1700000000000,
  "nonce": "q6urq6urq6urq6urq6urqw==",
  "cmd": "hotkey",
  "args": {"keys": ["ctrl", "shift", "m"]},
  "mac": "<32B base64>"
}
```

| フィールド | 型 | 内容 |
|---|---|---|
| `v` | 数値 | プロトコルバージョン。`1` 以外は `UNSUPPORTED_VERSION` |
| `dev` | 文字列 | 本体のデバイス ID。**`[A-Za-z0-9_.:-]` の 1〜64 文字**（それ以外の文字を含むものは `BAD_REQUEST`）。ペアリング時に登録される |
| `id` | 文字列 | リクエスト ID。**`[A-Za-z0-9_.:-]` の 1〜64 文字**。レスポンスで返る |
| `ts` | 数値 | Unix 時刻（ミリ秒） |
| `nonce` | 文字列 | 16 バイトの乱数（base64、標準アルファベット、パディングあり） |
| `cmd` | 文字列 | コマンド名 |
| `args` | オブジェクト | 値は **文字列または文字列の配列のみ**（数値・真偽値・null・入れ子は `BAD_REQUEST`） |
| `mac` | 文字列 | HMAC-SHA256（32 バイトの base64） |

未知のトップレベルフィールドは `BAD_REQUEST` です。

## 4. MAC の計算

`mac = HMAC-SHA256(token, canonical)`。`token` は 32 バイトの生バイト列（base64 を戻したもの）です。

**JSON を再シリアライズした結果は署名しません。** 次の固定順・長さ前置のバイト列に正規化します。キー順や空白の違いは MAC に影響しません。

```text
canonical = lp("ldp-agent/v1")
         || u32be(v) || lp(dev) || lp(id) || u64be(ts)
         || nonce（生の 16 バイト） || lp(cmd) || canon_args

lp(x)      = u32be(len(x)) || x                  （x は UTF-8 バイト列）
canon_args = u32be(n) || n 個の ( lp(key) || value )     （key はバイト順で昇順）
value      = 0x01 || lp(string)                           （文字列）
           | 0x02 || u32be(count) || count 個の lp(string)  （文字列の配列）
```

- 整数はすべてビッグエンディアン。
- 受信側は MAC を**定数時間比較**で検証する。
- 検証失敗・MAC なし・`dev` が未ペアリングは、区別せず `UNAUTHENTICATED`。

### テストベクタ（`hotkey`）

- token（base64）: `AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=`（バイト `00 01 02 ... 1f`）
- 入力: `v=1, dev="dev-1", id="msg-1", ts=1700000000000, nonce=AB×16, cmd="hotkey", args={"keys":["ctrl","shift","m"]}`
- canonical（hex）:

```text
0000000c6c64702d6167656e742f763100000001000000056465762d31000000056d73672d31
0000018bcfe56800abababababababababababababababab00000006686f746b657900000001
000000046b6579730200000003000000046374726c000000057368696674000000016d
```

（実際は改行なしの 1 本の hex 文字列）

- mac（base64）: `nzV0PGPqGxtAsUPmKQuOjZq73kxmuXIblPk+PtkyuCo=`

このベクタは `ldp-protocol` の `envelope::tests::test_vector_hotkey` で検証されており、本体側ホストテストでも同じ値を使います。

## 5. リプレイ対策

認証済みメッセージについて、次の順で検査します。

1. MAC を検証する（未検証のメッセージで nonce キャッシュを汚さないため、最初に行う）。
2. `|ts - now| > 30 秒` なら `STALE_TIMESTAMP`。
3. `(dev, nonce)` が過去 60 秒以内に使われていれば `REPLAY`。使われていなければ記録する。デバイスごとの上限（1024 件）または全体の上限（4096 件）に達している場合は `RATE_LIMITED`（1 台が他のデバイスの枠を使い切れないようにするため）。

ts の許容幅（30 秒）は nonce の保持期間（60 秒）より短いので、nonce が忘れられた後に同じメッセージを再送しても `STALE_TIMESTAMP` になります。本体は NTP 等で時刻を合わせてください。

## 6. コマンド

引数名は厳密で、未知の引数は `BAD_REQUEST` です。

| cmd | args | 内容 |
|---|---|---|
| `ping` | なし | 生存確認。`data` に `name` / `id` / `ver` を返す |
| `hello` | なし | 接続の認証（§2.3）。署名付き。`data` は `ping` と同じ |
| `pair` | `code`, `name`, `pk` | ペアリング（§2）。署名なし |
| `pair_confirm` | `confirm` | ペアリングの確定（§2）。署名付き。`hello` を兼ねる |
| `hotkey` | `keys`: 文字列配列（1〜6 個） | キーの組み合わせを送る。最後のキー以外を押したまま、最後のキーを押して離し、押したキーを逆順に離す |
| `text` | `s`: 文字列（1〜2048 バイト） | 文字列を入力する |
| `launch` | `target`: 文字列（1〜1024 バイト） | `http://` / `https://` の URL を既定ブラウザで開く。それ以外は設定 `launch_allowlist` に**完全一致**するものだけ起動する（不一致は `FORBIDDEN`）。`file:` や `javascript:` は常に拒否 |
| `media` | `action`: `play_pause` / `next` / `prev` / `vol_up` / `vol_down` / `mute` | メディアキーを送る |
| `run` | `id`: `[A-Za-z0-9_.-]{1,64}` | 設定ファイルの `[run.<id>]` に登録されたコマンドだけを実行する。シェルを経由せず `program` と `args` を直接起動する。未登録は `NOT_FOUND`。任意のコマンドは実行しない |
| `ui_ack` | §10.5 | 表示更新への応答 |

`hotkey.keys` のキー名（大文字小文字を区別しない）:
`ctrl` `alt` `shift` `meta`（別名: `control`, `option`/`opt`, `cmd`/`command`/`win`/`super`）、
`enter` `esc` `tab` `space` `backspace` `delete` `home` `end` `pageup` `pagedown` `up` `down` `left` `right`、
`f1`〜`f12`、および 1 文字のキー（`m` など）。未知の名前は `BAD_REQUEST` で、OS には何も送りません。

## 7. レスポンス（エージェント → 本体）

```json
{"id":"msg-1","ok":true}
{"id":"msg-1","ok":false,"err":"FORBIDDEN"}
{"id":"p1","ok":true,"data":{"pk":"...","confirm":"...","agent_id":"...","name":"..."}}
```

`id` はリクエストの `id` です。JSON が壊れていて `id` を取り出せない場合は空文字列になります。レート制限（§9）で拒否した `RATE_LIMITED` の応答は、JSON をパースする前に返すため、`id` が常に空になります。レスポンスは署名しません（成否は本体側で信頼しない前提で、エージェントの実行結果に MAC は不要。偽の `ok` で困る場合は `state` で状態を確認する）。

## 8. 状態の通知（push）

エージェントは、認証済み（§2.3）の接続へ、状態の変化を push します。認証が済んだ直後には、現在の状態を一括で送ります。

```json
{"event":"state","n":7,"key":"mute","value":"1","ts":1700000000000,"mac":"<32B base64>"}
```

| key | value |
|---|---|
| `mute` | `"1"` ミュート中 / `"0"` 解除（既定の録音デバイス、設定で再生デバイスにも変更可。取得できない間は通知しない） |
| `volume` | 既定の再生デバイスの音量。`"0"`〜`"100"` の 10 進整数（先頭の 0 や符号は付けない）。`""`（空文字列）は、いまの音量が分からないこと（出力デバイスがない、音量を変えられない出力、または 2 秒以内に調べられない）を表す |

`volume` の規則:

- `mute` の対象の設定にかかわらず、常に既定の再生デバイスの音量を送る。100% を超える増幅（PulseAudio など）は `"100"` とする。ミュートしても値は変わらない（ミュートは `mute` で分かる）。
- PC 側の操作（キーボード、ほかのアプリ）による変化も、1 秒以内に送る。
- 分かっていた音量が分からなくなったら、`""` を送る。本体は表示していた数字を消すこと（実際と違うかもしれない数字を残さないため）。一度も分かっていない間は何も送らない。
- 本体は、`ts` が古すぎて `volume` を破棄した時（§8.1）、表示していた数字を消すこと（届かなかった変化があるので、前の数字も今の値ではないため）。

本体は、知らない `key` を無視してください（§11。key は今後も増える）。

`mac = HMAC-SHA256(token, canonical)`、

```text
canonical = lp("ldp-agent/v1/event") || cnonce（16 バイト） || u64be(n)
         || lp("state") || lp(key) || lp(value) || u64be(ts)
```

### 8.1 エージェント → 本体のリプレイ対策（`n` と `cnonce`）

`state` / `ui` / `ui_chunk` / `ui_clear` のすべてに、次の 2 つを入れて MAC の対象にします。

- **`n`**（u64）: 接続ごとに **1 から** 1 ずつ増えるカウンタ。4 種類のメッセージで**共通の 1 つ**の列を使い、エージェントは送るたびに 1 増やす（`ui` と `ui_chunk` はそれぞれ別の値を使う）。JSON の数値フィールド `n` として載せる。
- **`cnonce`**: §2.3 の、その接続の認証メッセージ（`hello` / `pair_confirm`）の `nonce`（16 バイトの生値）。JSON には載せず、canonical にだけ含める。

本体は次の順で検査し、**失敗したメッセージは破棄**します（状態は変えない）。

1. `cnonce` を使って MAC を検証する。失敗は破棄（`ui` / `ui_chunk` / `ui_clear` では `ui_ack` で `UNAUTHENTICATED`）。
2. `|ts - now| > 30 秒` なら破棄（`STALE_TIMESTAMP`）。
3. `n` が「その接続で最後に受理した `n`」より**大きくない**なら破棄（`REPLAY`）。大きければ「最後に受理した `n`」を更新する。

これにより、記録したメッセージの再送（同じ接続内）は `n` で、別の接続への再送は `cnonce` で検出されます。レスポンス（§7）は引き続き署名しません。

`ldp-protocol` の `ui::Reassembler`（`accept_state` / `accept_ui` / `accept_chunk` / `accept_clear`）がこの検査の参照実装です。

#### テストベクタ（`state`）

§4 と同じ token、`cnonce` = `CD` × 16、`n=7, key="mute", value="1", ts=1700000000000`。

- canonical（hex）:

```text
000000126c64702d6167656e742f76312f6576656e74cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd0000
000000000007000000057374617465000000046d75746500000001310000018bcfe56800
```

- mac（base64）: `yZBDgYBJaq7UIDdg0FACp9Ngm/BRpeh1TxEcUa7s/mA=`

`ldp-protocol` の `envelope::tests::test_vector_state` で検証されています。

## 9. エラーコード

| コード | 意味 |
|---|---|
| `BAD_REQUEST` | JSON・フィールド・引数の形式が不正 |
| `UNSUPPORTED_VERSION` | `v` が未対応 |
| `UNAUTHENTICATED` | MAC 不正・MAC なし・未ペアリング |
| `STALE_TIMESTAMP` | `ts` が現在時刻から 30 秒を超えてずれている |
| `REPLAY` | nonce の再使用、または `n` が最後に受理した値以下（§8.1） |
| `RATE_LIMITED` | レート制限、nonce キャッシュの上限、またはデバイスごとの接続数の上限 |
| `MSG_TOO_LARGE` | 4096 バイト超 |
| `UNKNOWN_CMD` | 未知のコマンド |
| `FORBIDDEN` | 許可リスト外（`launch`） |
| `NOT_FOUND` | 登録のない `run` ID |
| `PAIR_REJECTED` | ペアリングコードが違う、または窓が閉じている／期限切れ |
| `PAIR_LOCKED` | 失敗回数超過でロック中 |
| `INPUT_FAILED` | OS への入力・起動に失敗（権限不足など） |
| `UNSUPPORTED` | その環境では未対応（例: Linux Wayland の uinput 未実装） |
| `INTERNAL` | エージェント内部の失敗 |
| `UI_BAD_TARGET` | `target` の種別または番号が範囲外 |
| `UI_BAD_IMAGE` | 画像の形式・寸法・サイズが不正 |
| `UI_TOO_LARGE` | 画像が 32768 バイトを超える |
| `UI_SEQ` | チャンクの順序・オフセット・欠落・タイムアウト |
| `UI_HASH` | 受信した画像の SHA-256 が `ui` の宣言と一致しない |

### レート制限

接続ごとのトークンバケットで、**バースト 20 通、毎秒 10 通**で補充します。超過したメッセージは `RATE_LIMITED` で拒否し、実行しません。JSON のパースより前に判定するため、未認証の接続でもこの制限がかかります。

## 10. 表示の書き換え（`ui` / `ui_chunk` / `ui_clear`、#35）

エージェントが本体のキー（90×90）またはダイヤル横の画面スロット（60×90）の表示を、ラベル・色・画像で上書きするための、**エージェント → 本体**のメッセージです。主な用途は「PC のミュート状態を手元のキーで分かるようにする」ことです。

すべて §8 の `state` と同様に署名し（`mac = HMAC-SHA256(token, canonical)`）、`n` と `cnonce`（§8.1）を canonical に含めます。本体は、認証済み（ペアリング済みのトークンで MAC 検証できた）接続のメッセージだけを処理します。MAC 不正・未ペアリングの相手からのメッセージ、`ts` が範囲外のもの、`n` が最後に受理した値以下のもの（再送）は**破棄**し、`ui_ack` でエラーを返します。

### 10.1 target

```json
{"kind":"key","id":3}
```

| kind | id の範囲 | 画像サイズ（w×h） |
|---|---|---|
| `key` | 0〜11 | 90×90 |
| `knob` | 0〜5（ダイヤル横の画面スロット） | 60×90 |

範囲外は `UI_BAD_TARGET`。

### 10.2 `ui`

```json
{"event":"ui","seq":1,"target":{"kind":"key","id":3},
 "label":"MUTED","fg":"#ffffff","bg":"#cc0000",
 "n":2,
 "image":{"format":"rgb565","w":90,"h":90,"size":16200,"sha256":"<64 桁の小文字 hex>"},
 "ts":1700000000000,"mac":"<32B base64>"}
```

| フィールド | 内容 |
|---|---|
| `seq` | 更新の通し番号（u32）。`ui_chunk` と `ui_ack` で同じ値を使う |
| `n` | §8.1 の接続ごとのカウンタ（u64、canonical に含める） |
| `target` | §10.1 |
| `label` | 省略可。32 バイト以内、制御文字なし |
| `fg` / `bg` | 省略可。`#rrggbb`（受信側は大文字小文字を許容。エージェントは小文字で送る） |
| `image` | 省略可。後続の `ui_chunk` で送るデータの宣言 |
| `image.format` | `rgb565`（リトルエンディアン、行優先、ヘッダなし。`size = w*h*2` でなければ `UI_BAD_IMAGE`）または `png`（エージェントが対象サイズに合わせて縮小済みのもの） |
| `image.w` / `image.h` | target の画像サイズと**一致**すること（不一致は `UI_BAD_IMAGE`） |
| `image.size` | 全体のバイト数。1〜32768（0 または超過は `UI_TOO_LARGE`） |
| `image.sha256` | 全体の SHA-256（最終検証用） |

省略したフィールドは「設定どおりの表示」のまま変えません。`image` がなければ、`ui` 1 通で更新が完了します。エージェント（`ldp-agent ui set`）は画像を常に `rgb565` で送るため、本体側に PNG デコーダは必須ではありません（`png` は将来のために定義）。

canonical:

```text
canon_ui = lp("ldp-agent/v1/ui") || cnonce || u64be(n) || u64be(ts) || u32be(seq)
         || lp(kind) || u32be(id)
         || opt(label) || optcolor(fg) || optcolor(bg) || image

opt(label)  = 0x00 | 0x01 || lp(label)
optcolor(c) = 0x00 | 0x01 || r || g || b              （3 バイトの生値）
image       = 0x00 | 0x01 || lp(format) || u32be(w) || u32be(h)
                          || u32be(size) || sha256（32 バイトの生値）
```

### 10.3 `ui_chunk`

画像データは 4096 バイト制限を超えるため、分割して送ります。

```json
{"event":"ui_chunk","n":3,"seq":1,"offset":0,"data":"<base64>","last":false,
 "ts":1700000000000,"mac":"<32B base64>"}
```

- チャンクの生データは **最大 2048 バイト**（base64 で約 2.7 KB、JSON 全体で 4096 バイト未満）。
- 画像全体は **最大 32768 バイト**。key の rgb565 は 16200 バイト（8 チャンク）、knob は 10800 バイト（6 チャンク）。
- `offset` は、これまでに受け取ったバイト数と**一致**しなければならない（順序通り、欠落・重複なし）。不一致は `UI_SEQ`。
- `last` は、このチャンクで `image.size` に到達するときだけ `true`（食い違いは `UI_SEQ`）。
- 宣言サイズを超える場合は `UI_TOO_LARGE`。
- 完了時に全体の SHA-256 を `image.sha256` と比較し、不一致なら `UI_HASH`。**検証が通るまで表示は変えない。**
- 各チャンクも個別に署名する（`ts` と `n` の検査も `ui` と同じ。チャンクの `n` は `ui` より大きい値になる）。

```text
canon_ui_chunk = lp("ldp-agent/v1/ui_chunk") || cnonce || u64be(n) || u64be(ts) || u32be(seq)
               || u32be(offset) || lp(生データ) || last（0x00 | 0x01）
```

転送の規則:

- 転送中の状態は target ごとに 1 つ。同じ target に新しい `ui` が来たら、転送中のものは破棄する。
- `ui` の受信から 5 秒以内に完了しなければ破棄する（以降のチャンクは `UI_SEQ`）。
- 対応する `ui` のないチャンクは `UI_SEQ`。

### 10.4 `ui_clear`

```json
{"event":"ui_clear","n":4,"target":{"kind":"key","id":3},"ts":1700000000000,"mac":"<32B base64>"}
```

指定 target の上書きを解除し、設定どおりの表示に戻します。canonical:

```text
canon_ui_clear = lp("ldp-agent/v1/ui_clear") || cnonce || u64be(n) || u64be(ts) || lp(kind) || u32be(id)
```

### 10.5 応答 `ui_ack`（本体 → エージェント）

通常のエンベロープ（§3、署名あり）で送ります。`args` は文字列のみです。

```json
{"v":1,"dev":"ld-1234","id":"a1","ts":...,"nonce":"...","cmd":"ui_ack",
 "args":{"seq":"1","ok":"1"},"mac":"..."}
{"v":1,"dev":"ld-1234","id":"a2","ts":...,"nonce":"...","cmd":"ui_ack",
 "args":{"seq":"1","ok":"0","err":"UI_HASH"},"mac":"..."}
```

- `ok` は `"1"`（表示に反映した）または `"0"`。`ok="0"` のときは `err` に §9 のコードを入れる。`ok="1"` のときに `err` があるのは不正。
- 本体は更新を**表示に反映した後**に `ok="1"` を返す。目標は、`ui`（最後のチャンク）の受信から表示の反映まで **1 秒以内**。

### 10.6 切断時の復帰（revert）

- 本体は、エージェントとの接続が切れたら（WebSocket の切断、または再接続の開始時）、**すべての上書きを破棄し、設定（config.json）どおりの表示に戻す**。転送中の `ui` も破棄する。
- 上書きは本体の RAM 上だけに保持し、永続化しない。本体の再起動でも消える。
- エージェント側は、再接続して認証が済んだとき、現在の状態からルールを再評価し、必要な `ui` を送り直す。
- ペアリング解除（`unpair`）されたデバイスの接続は、次の push（または次のメッセージ）の時点で切断される。

### 10.7 テストベクタ（`ui`）

§4 と同じ token を使います。

- 入力: `cnonce=CD×16, n=2, seq=1, target={key,3}, label="MUTED", fg=#ffffff, bg=#cc0000, 画像なし, ts=1700000000000`
- canonical（hex）:

```text
0000000f6c64702d6167656e742f76312f7569cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd0000000000
0000020000018bcfe5680000000001000000036b65790000000301000000054d5554454401ffffff
01cc000000
```

（実際は改行・空白なしの 1 本の hex 文字列）

- mac（base64）: `JDevP3Bbf4ZuoU5aEH1o8QIoQPvlMl2a+KQn23S07kg=`

`ldp-protocol` の `ui::tests::test_vector_ui_header` で検証されています。

`ui_clear` のベクタ（`cnonce=CD×16, n=3, target={key,3}, ts=1700000000000`）:

```text
000000156c64702d6167656e742f76312f75695f636c656172cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd
00000000000000030000018bcfe56800000000036b657900000003
```

mac（base64）: `WUwOsmNQWw3qsmYT4PfH3RIlV2TABuf3WIZ4IMYjCM4=`（`ui::tests::test_vector_ui_clear`）デバイス側受信の参照実装は `ldp_protocol::ui::Reassembler` です（ファームのホストテストはこれと同じ入力で確認する）。

### 10.8 ルール（エージェント設定）

「トリガー → 表示の変更」はエージェントの TOML に書きます（形式は `pc-agent/README.md`）。MVP では `trigger = "mute"` だけを実装しています。前面アプリの変化・コマンド出力などのトリガーは #35 で追う未実装です。

## 11. 互換性

- `v` は整数 1。後方互換のない変更でのみ上げます。
- 新しいコマンド・エラーコード・`state` の key は、`v` を上げずに追加することがあります。本体は未知の `state` key・`event` を無視してください。
