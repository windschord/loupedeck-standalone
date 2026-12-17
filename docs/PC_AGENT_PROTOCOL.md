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
| 同時接続数 | 16。超過分は切断 |
| 無通信タイムアウト | 最初のメッセージまで 10 秒、以降 300 秒 |

バイナリフレームは受け付けません（`BAD_REQUEST` を返して切断します）。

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

1. ユーザーがエージェントで「ペアリングコードを表示」（トレイメニュー、または起動オプション `--pair`）を実行する。エージェントは **6 桁の数字コード**を表示する。
2. 本体が `pair` コマンドを送る。このメッセージだけは `mac` なしで受け付ける。

```json
{"v":1,"id":"p1","dev":"ld-1234","ts":1700000000000,"nonce":"<16B base64>",
 "cmd":"pair","args":{"code":"123456","name":"Loupedeck"}}
```

3. コードが正しければ、エージェントは 32 バイトの乱数トークンを生成し、レスポンスで返す。

```json
{"id":"p1","ok":true,"data":{"token":"<32B base64>","agent_id":"0123456789abcdef","name":"desk"}}
```

4. 本体はトークンを保存する（本体側 NVS 等）。エージェントは OS のキーリング（Keychain / 資格情報マネージャー / Secret Service）に保存する。キーリングが使えない場合のみ、`tokens.json`（Unix では 0600）に退避する。

ペアリングコードの規則:

- 有効期間 5 分、1 回使うと失効する。
- 5 回間違えるとロックされ（`PAIR_LOCKED`）、コードを再発行するまで正しいコードでも拒否する。
- 失敗した `pair` では接続を切る。
- コードは平文で送られる（v1 は TLS なし）。ペアリングは信頼できる LAN で行うこと。

未ペアリングの `dev` からの `pair` 以外のコマンドは、すべて `UNAUTHENTICATED` で拒否します。同じ接続で認証失敗が 3 回続くと切断します。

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
| `dev` | 文字列 | 本体のデバイス ID（1〜64 文字）。ペアリング時に登録される |
| `id` | 文字列 | リクエスト ID（1〜64 文字）。レスポンスで返る |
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
3. `(dev, nonce)` が過去 60 秒以内に使われていれば `REPLAY`。使われていなければ記録する。キャッシュが満杯（4096 件）の場合は `RATE_LIMITED`。

ts の許容幅（30 秒）は nonce の保持期間（60 秒）より短いので、nonce が忘れられた後に同じメッセージを再送しても `STALE_TIMESTAMP` になります。本体は NTP 等で時刻を合わせてください。

## 6. コマンド

引数名は厳密で、未知の引数は `BAD_REQUEST` です。

| cmd | args | 内容 |
|---|---|---|
| `ping` | なし | 生存確認。`data` に `name` / `id` / `ver` を返す |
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
{"id":"p1","ok":true,"data":{"token":"..."}}
```

`id` はリクエストの `id` です。JSON が壊れていて `id` を取り出せない場合は空文字列になります。レスポンスは署名しません（成否は本体側で信頼しない前提で、エージェントの実行結果に MAC は不要。偽の `ok` で困る場合は `state` で状態を確認する）。

## 8. 状態の通知（push）

エージェントは認証済みの接続へ、状態の変化を push します。接続の認証が済んだ直後には、現在の状態を一括で送ります。

```json
{"event":"state","key":"mute","value":"1","ts":1700000000000,"mac":"<32B base64>"}
```

| key | value |
|---|---|
| `mute` | `"1"` ミュート中 / `"0"` 解除（既定の録音デバイス、設定で再生デバイスにも変更可。取得できない間は通知しない） |

`mac = HMAC-SHA256(token, canonical)`、

```text
canonical = lp("ldp-agent/v1/event") || lp("state") || lp(key) || lp(value) || u64be(ts)
```

本体は MAC と `ts`（±30 秒）を検証し、失敗したメッセージは破棄します。

## 9. エラーコード

| コード | 意味 |
|---|---|
| `BAD_REQUEST` | JSON・フィールド・引数の形式が不正 |
| `UNSUPPORTED_VERSION` | `v` が未対応 |
| `UNAUTHENTICATED` | MAC 不正・MAC なし・未ペアリング |
| `STALE_TIMESTAMP` | `ts` が現在時刻から 30 秒を超えてずれている |
| `REPLAY` | nonce の再使用 |
| `RATE_LIMITED` | レート制限、または nonce キャッシュ満杯 |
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

接続ごとのトークンバケットで、**バースト 20 通、毎秒 10 通**で補充します。超過したメッセージは `RATE_LIMITED` で拒否し、実行しません。認証に先立って判定するため、未認証の接続でもこの制限がかかります。

## 10. 表示の書き換え（`ui` / `ui_chunk` / `ui_clear`、#35）

エージェントが本体のキー（90×90）またはダイヤル横の画面スロット（60×90）の表示を、ラベル・色・画像で上書きするための、**エージェント → 本体**のメッセージです。主な用途は「PC のミュート状態を手元のキーで分かるようにする」ことです。

すべて §8 の `state` と同様に署名します（`mac = HMAC-SHA256(token, canonical)`）。本体は、認証済み（ペアリング済みのトークンで MAC 検証できた）接続のメッセージだけを処理します。MAC 不正・未ペアリングの相手からのメッセージは**破棄**し、`ui_ack` でエラーを返します。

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
 "image":{"format":"rgb565","w":90,"h":90,"size":16200,"sha256":"<64 桁の小文字 hex>"},
 "ts":1700000000000,"mac":"<32B base64>"}
```

| フィールド | 内容 |
|---|---|
| `seq` | 更新の通し番号（u32）。`ui_chunk` と `ui_ack` で同じ値を使う |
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
canon_ui = lp("ldp-agent/v1/ui") || u64be(ts) || u32be(seq)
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
{"event":"ui_chunk","seq":1,"offset":0,"data":"<base64>","last":false,
 "ts":1700000000000,"mac":"<32B base64>"}
```

- チャンクの生データは **最大 2048 バイト**（base64 で約 2.7 KB、JSON 全体で 4096 バイト未満）。
- 画像全体は **最大 32768 バイト**。key の rgb565 は 16200 バイト（8 チャンク）、knob は 10800 バイト（6 チャンク）。
- `offset` は、これまでに受け取ったバイト数と**一致**しなければならない（順序通り、欠落・重複なし）。不一致は `UI_SEQ`。
- `last` は、このチャンクで `image.size` に到達するときだけ `true`（食い違いは `UI_SEQ`）。
- 宣言サイズを超える場合は `UI_TOO_LARGE`。
- 完了時に全体の SHA-256 を `image.sha256` と比較し、不一致なら `UI_HASH`。**検証が通るまで表示は変えない。**
- 各チャンクも個別に署名する。

```text
canon_ui_chunk = lp("ldp-agent/v1/ui_chunk") || u64be(ts) || u32be(seq)
               || u32be(offset) || lp(生データ) || last（0x00 | 0x01）
```

転送の規則:

- 転送中の状態は target ごとに 1 つ。同じ target に新しい `ui` が来たら、転送中のものは破棄する。
- `ui` の受信から 5 秒以内に完了しなければ破棄する（以降のチャンクは `UI_SEQ`）。
- 対応する `ui` のないチャンクは `UI_SEQ`。

### 10.4 `ui_clear`

```json
{"event":"ui_clear","target":{"kind":"key","id":3},"ts":1700000000000,"mac":"<32B base64>"}
```

指定 target の上書きを解除し、設定どおりの表示に戻します。canonical:

```text
canon_ui_clear = lp("ldp-agent/v1/ui_clear") || u64be(ts) || lp(kind) || u32be(id)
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

- 入力: `seq=1, target={key,3}, label="MUTED", fg=#ffffff, bg=#cc0000, 画像なし, ts=1700000000000`
- canonical（hex）:

```text
0000000f6c64702d6167656e742f76312f75690000018bcfe5680000000001000000036b6579
0000000301000000054d5554454401ffffff01cc000000
```

（改行なしの 1 本の hex 文字列）

- mac（base64）: `8AHzymNirEnYXprmQU7dhArxMjutzmCY780L0FQzGBA=`

`ldp-protocol` の `ui::tests::test_vector_ui_header` で検証されています。デバイス側受信の参照実装は `ldp_protocol::ui::Reassembler` です（ファームのホストテストはこれと同じ入力で確認する）。

### 10.8 ルール（エージェント設定）

「トリガー → 表示の変更」はエージェントの TOML に書きます（形式は `pc-agent/README.md`）。MVP では `trigger = "mute"` だけを実装しています。前面アプリの変化・コマンド出力などのトリガーは #35 で追う未実装です。

## 11. 互換性

- `v` は整数 1。後方互換のない変更でのみ上げます。
- 新しいコマンド・エラーコード・`state` の key は、`v` を上げずに追加することがあります。本体は未知の `state` key・`event` を無視してください。
