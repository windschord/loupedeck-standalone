# Spotify 操作 (Web API)

キー / ノブ / ボタンから **PC なしで** Spotify を操作する機能。再生/一時停止、再生、一時停止、次/前の曲、音量 (上げる/下げる/指定)、シャッフル、リピートと、スクリプト (Berry) からの「再生中の曲」の取得に対応する。

## 概要と制限

* **この機器は音を出さない。** Spotify Web API で、アカウントの Spotify Connect デバイス (スマホ、PC のアプリ、スマートスピーカー等) を遠隔操作するだけ。操作対象は「再生中の (または直近に使った) アクティブなデバイス」。どのデバイスも起動していないと `NO_ACTIVE_DEVICE` になる。
* **Spotify Premium が必要。** Player 系エンドポイント (再生/停止/スキップ/音量等) は Premium アカウント専用 (Free では 403)。
* Developer アプリ ("Personal tier"、旧 Development Mode) は **アプリの所有者が Premium であること**が必要で、**利用できるユーザーは最大 5 人**。自分と家族用の個人利用を想定した範囲に収まる。
* スコープ: `user-read-playback-state user-modify-playback-state user-read-currently-playing`。
* 音量変更に対応しないデバイス (一部のスピーカー、TV 等) は音量操作が 403 になる。
* レート制限 (429) があるため、スクリプトでの `now_playing()` の連続呼び出しは 5 秒以上の間隔にする。

## 仕組み

```
キー/ノブ → アクションワーカー ──HTTPS──> api.spotify.com  (spotify アクション)
Berry (script タスク) ──────────HTTPS──> api.spotify.com  (spotify.now_playing / spotify.cmd)
Web UI ─ REST (/api/spotify/*) ─> spotify コンポーネント ─HTTPS─> accounts.spotify.com (トークン)
```

### コンポーネント

| ファイル | 役割 |
|---|---|
| `components/spotify/spotify_core.c` | ESP-IDF に依存しない純粋なロジック (PKCE の base64url、認可 URL / フォーム生成、貼り付けた URL の解析、アクション引数の検証、音量計算、応答 JSON の解析)。ホストでテストする (`components/spotify/test`) |
| `components/spotify/spotify.c` | NVS 保存、PSA による乱数/SHA-256、`esp_http_client` (証明書バンドルで検証)、トークン更新、Player 呼び出し、`spotify` アクション型の登録 |
| `components/webui/webui.c` | `/api/spotify*` (状態、Client ID、認可開始、認可完了、解除) |
| `components/script/script_mods.c`, `script_host_esp.c` | Berry の `spotify` モジュール |

`spotify_init()` は `app_main` で `actions_init()` の後、`config_init()` の前に呼ぶ (設定の検証が `spotify` 型を知っている必要がある)。初期化に失敗してもほかの機能は動き、Web UI の Spotify API は 503 を返す。

### 認可 (Authorization Code + PKCE)

Client Secret を機器に置かない PKCE を使う。Redirect URI は `https` かループバックの IP リテラルでなければ登録できず (`localhost` は不可)、機器は LAN 内の平文 http なので、**`http://127.0.0.1:8888/callback`** を登録し、リダイレクト先を開けないことを前提に **URL を貼り付ける**方式にしている。

1. Web UI の「Spotify」タブで「認可を開始」。機器が `code_verifier` / `state` を乱数で作り (RAM のみ)、`code_challenge = BASE64URL(SHA256(verifier))` を付けた認可 URL を返す。
2. ブラウザで URL を開き Spotify にログインして許可する。
3. `127.0.0.1:8888` に飛ばされるが、PC では何も待ち受けていないので「接続できません」になる。**この時のアドレスバーの URL (`...?code=...&state=...`)** をコピーして Web UI に貼り付ける (`code` だけでも可)。
4. 機器が `state` を照合し、`https://accounts.spotify.com/api/token` で `grant_type=authorization_code` のトークン交換を行い、refresh token を NVS に保存する。

### トークンの保存

| 項目 | 保存先 | API への出力 |
|---|---|---|
| refresh token | **NVS** (名前空間 `spotify`, キー `refresh`)。`config.json` には入らない | しない |
| Client ID | **NVS** (キー `client_id`)。秘密ではないが、`config.json` を書き出し/貼り替えしても連携が消えないよう NVS に置いた | `GET /api/spotify` で返す |
| access token (1 時間) | RAM のみ。期限の 60 秒前に refresh token で更新 | しない |
| `code_verifier` / `state` | RAM のみ (30 分で失効。再起動で消えるので認可をやり直す) | しない |

* 更新時に refresh token が新しく返ってきた場合 (ローテーション) は NVS を更新する。
* NVS は暗号化していない。flash を物理的に読み出せる相手には読まれる (この機器全般の前提と同じ。README の「認証は未実装」も参照)。
* Client ID を変更する / 「連携を解除」すると refresh token を消す。解除してもアカウント側の許可は残るので、完全に取り消すには https://www.spotify.com/account/apps/ で削除する。

### スレッドとエラー処理

* USB コールバックはブロックしない (README のスレッド方針のまま)。`spotify` アクションは**アクションワーカー**で実行され、HTTPS で待つ。ワーカーのスタックは TLS のため 12KB (旧 8KB)。
* ネットワーク処理は 1 本のミューテックスで直列化する。ソケット操作ごとに 5 秒のタイムアウト。ほかの要求が処理中で 20 秒 (アクション) / 10 秒 (スクリプト) 待っても取れなければ失敗にする。
* 状態 (Client ID・トークン・最後のエラー) は別の短いロックで守るので、Web UI の状態取得はネットワーク処理に待たされない。
* HTTP 応答の扱い: 200/202/204 = 成功。**401** = access token を更新して **1 回だけ**再試行。**404** `NO_ACTIVE_DEVICE` = 分かりやすい日本語のメッセージを `last_error` とログに出す。**403** = Premium でない / デバイスが非対応。**429** = `Retry-After` を読んでメッセージに出し、**待たずに失敗**にする (ワーカーを長く止めない)。それ以外は HTTP ステータスと Spotify のメッセージ。
* 失敗の理由は `GET /api/spotify` の `last_error` (Web UI に表示) と、ESP のログに残る。次に成功すると消える。

### 音量 (上げる/下げる) の動かし方

`volume_up` / `volume_down` は「現在の音量 + step」を 0..100 に丸めて `PUT /me/player/volume` する。現在の音量は

* 直近 10 秒以内にこの機器が設定した (または読んだ) 値があればそれを使う (ノブを回している間は 1 ステップあたり HTTPS 1 回で済む)。
* なければ `GET /me/player` で読む (その分 1 回多い)。

トレードオフ: 10 秒以内に別の端末で音量を変えると、ノブの次の 1 ステップがその変更を上書きする。ノブの動きの機敏さを優先した選択。それでも 1 ステップ 0.3〜0.5 秒かかり、ノブを速く回すと動作が溜まる (アクションキューは 16 件、1 イベントあたり最大 4 ステップ)。`step` を大きめ (5〜10) にするのがコツ。`device_id` を指定しても、`volume_up`/`down` の基準になるのはアクティブなデバイスの音量。

## セットアップ

1. https://developer.spotify.com/dashboard でログインし (アプリ所有者は Premium)、**Create app**。
   * App name / description は任意。
   * **Redirect URIs** に `http://127.0.0.1:8888/callback` を追加 (`localhost` ではなく `127.0.0.1` の数値、末尾まで一字一句同じにする)。
   * **Which API/SDKs are you planning to use?** は **Web API** にチェック。
2. アプリの Settings から **Client ID** をコピーする (Client Secret は不要・使わない)。
3. 機器の Web UI (`http://loupedeck-standalone.local/`) → **Spotify** タブ → Client ID を貼って「保存」。
4. 「認可を開始」→ 出てきたリンクを開き、Spotify にログインして「同意する」。
5. ブラウザがエラーになったら、アドレスバーの URL 全体をコピーして貼り付け、「連携を完了」。
6. 「動作テスト」の各ボタンで確認する (スマホなどで Spotify を一度再生してから)。
7. 残りは下の設定例の action を `config.json` やキー編集パネルに設定する。

所有者以外のアカウントで使う場合は、Dashboard の **User Management** にそのアカウントのメールアドレスを追加しておく (最大 5 人。所有者本人は不要)。

## アクション

```json
{"type":"spotify","op":"play_pause|play|pause|next|prev|volume_up|volume_down|volume_set|shuffle|repeat",
 "step": 5, "value": 50, "device_id": "..."}
```

| op | 動作 | パラメータ |
|---|---|---|
| `play_pause` | 再生中なら一時停止、そうでなければ再生 (状態を `GET /me/player` で確認するので 2 回の通信) | |
| `play` / `pause` | 再生 (再開) / 一時停止 | |
| `next` / `prev` | 次の曲 / 前の曲 | |
| `volume_up` / `volume_down` | 音量 ± `step` (0..100 に丸める) | `step` 1..100 (既定 5) |
| `volume_set` | 音量を `value` に設定 | `value` 0..100 (必須) |
| `shuffle` | シャッフルの切り替え | |
| `repeat` | リピートを off → context (コンテキスト) → track (1 曲) → off と順送り | |

`device_id` (任意) を付けるとそのデバイスに送る (`[A-Za-z0-9_-]`、63 文字まで)。省略するとアクティブなデバイス。`/api/actions/test` にも使える。検証は設定の保存時 (`PUT /api/config`) と `actions/test` で行われ、不正な `op` や範囲外の値は 400 になる。

### 設定例

```json
{
  "pages": [{
    "name": "Music",
    "keys": [
      { "index": 0, "bg": "#1DB954", "label": "Play", "action": {"type":"spotify","op":"play_pause"} },
      { "index": 1, "bg": "#202020", "label": "Prev", "action": {"type":"spotify","op":"prev"} },
      { "index": 2, "bg": "#202020", "label": "Next", "action": {"type":"spotify","op":"next"} },
      { "index": 3, "bg": "#202020", "label": "Shuf", "action": {"type":"spotify","op":"shuffle"} },
      { "index": 4, "bg": "#202020", "label": "Rep",  "action": {"type":"spotify","op":"repeat"} },
      { "index": 5, "bg": "#103010", "label": "Vol 30", "action": {"type":"spotify","op":"volume_set","value":30} }
    ],
    "knobs": [
      { "index": 5,
        "cw":    {"type":"spotify","op":"volume_up","step":5},
        "ccw":   {"type":"spotify","op":"volume_down","step":5},
        "press": {"type":"spotify","op":"play_pause"} }
    ],
    "buttons": [
      { "index": 0, "color": "#1DB954", "action": {"type":"spotify","op":"play_pause"} },
      { "index": 1, "color": "#FFFFFF", "action": {"type":"spotify","op":"prev"} },
      { "index": 2, "color": "#FFFFFF", "action": {"type":"spotify","op":"next"} }
    ]
  }]
}
```

## Berry (スクリプト) から

`spotify` モジュール (`import` 不要。`ld`/`net` と同じくグローバルで見える)。

| 関数 | 説明 |
|---|---|
| `spotify.now_playing()` | 再生中の情報 `{"title","artist","device","is_playing","shuffle","repeat" [,"volume"]}`。アクティブなデバイスが無い/通信失敗は `nil` (失敗の理由は `spotify.error()`)。`volume` はデバイスが音量を返さないとき欠ける。曲名・アーティスト・デバイス名は UTF-8 で 95/95/47 バイトまで |
| `spotify.cmd(op [, value])` | アクションと同じ `op` を実行して `bool` を返す。`value` は `volume_set` の音量、`volume_up/down` の step。不正な `op` / 範囲外は `false` |
| `spotify.error()` | 直近の呼び出しの失敗理由 (成功すると空文字) |

`net.http` と同様に **`script` タスク上で同期実行**される (HTTPS で 0.3〜1 秒、その間ほかのスクリプトイベントは待たされる)。かかった時間はハンドラの時間予算に数えず、監視タイマーの猶予も `net.http` と同じ (60 秒) まで延びる。アクションワーカーとの間は、ネットワーク用の 1 本のロックを (タイムアウト付きで) 取り合うだけで、一方が他方を待つ構造ではないためデッドロックしない。ロックが 10 秒取れなければ `false`/`nil` になる。

引数の個数や型の誤りは他のモジュールと同じく `type_error` になる。

### 例: キー 0 に再生中の曲名を表示 (5 秒ごと)

```berry
# main.be
var last = nil

def refresh()
  var np = spotify.now_playing()
  var text = np ? np['title'] : '(停止中)'
  if text == last return end     # 変わらなければ再描画しない
  last = text
  ld.label(0, text)              # 47 バイトを超える分は切り捨て。日本語はフォントのアップロードが必要
  ld.bg(0, (np && np['is_playing']) ? '#1DB954' : '#202020')
end

def on_tick() refresh() end
ld.tick(5000)                    # Spotify のレート制限のため 5 秒以上にする
refresh()
```

ノブ/キーの操作自体は `spotify` アクション (ワーカーで実行) の方が、スクリプトタスクを塞がないので向いている。スクリプトは「表示」と、状態に応じた分岐が要る場合に使う。

## トラブルシューティング

| 症状 / `last_error` | 原因と対処 |
|---|---|
| `NO_ACTIVE_DEVICE` (404) | アクティブな Spotify デバイスが無い。スマホや PC の Spotify アプリで一度再生してから操作する。しばらく放置するとデバイスが非アクティブになる |
| 401 / 「認証に失敗しました」「連携が失効しました」 | refresh token が無効 (アカウント側で許可を取り消した、Client ID を変えた、など)。Web UI で「連携を解除」→ 認可をやり直す。401 は自動で 1 回更新して再試行している |
| 403 「Premium が必要」 | Premium でないアカウント、またはそのデバイスが操作 (音量など) に非対応。Developer アプリの所有者が Premium でない場合も 403 |
| 429 | レート制限。`Retry-After` の秒数あけてから再実行。ノブを速く回しすぎない / スクリプトの `now_playing()` を間引く |
| 「コードが無効か期限切れです」 | 認可コードは 1 回限りで短時間のみ有効。「認可を開始」からやり直し、URL を貼る。別のブラウザで開いた古い URL を貼っていないか確認 |
| 「state が一致しません」 | 「認可を開始」を押し直した後に古い URL を貼った。最新のリンクで許可して貼り直す |
| `INVALID_CLIENT` / 「Client ID が正しくない」 | Client ID の貼り間違い。または Dashboard の Redirect URI が `http://127.0.0.1:8888/callback` と完全一致していない |
| `Spotify に接続できません` | ネットワーク (DNS / ルーター) か TLS。機器は証明書バンドルで検証する。`https://` のアクション (`http` タイプ) が通るか確認。時計: ファームウェアは SNTP を使っていない。証明書の有効期限の検査は mbedTLS の設定 (`CONFIG_MBEDTLS_HAVE_TIME_DATE`) に依存し、検査が有効で時刻が大きくずれていると TLS が失敗する可能性がある (未確認) |
| 音量が変わらない | デバイスが音量変更に非対応 (403)、または 10 秒以内の別端末での変更が上書きされた (上の「音量の動かし方」) |
| `別のリクエストが処理中` | 前のリクエスト (通信が遅い) がまだ終わっていない。しばらくして再試行 |

## テスト

`components/spotify/test/run_host_test.sh` (CI の `host-tests` で `-Wall -Wextra -Werror`、ASan+UBSan、カバレッジ計測つき): RFC 7636 付録 B のテストベクタ (verifier → challenge)、base64url (RFC 4648 のベクタと容量境界)、認可 URL / フォームのエンコード、貼り付け入力の解析 (URL / クエリのみ / コードのみ / `#` / 不正な `%` / `state` 不一致 / `error=` / 長さ境界)、アクション引数の検証表、音量の丸め、応答 JSON の解析 (null の音量、エピソード、UTF-8 の切り詰め)。Berry の `spotify` モジュールはスタブのホストで `host_smoke` / `host_hardening` が検証する。
`spotify.c` (NVS、`esp_http_client`、PSA、FreeRTOS) と Web UI のハンドラはホストでは実行できず、ファームウェアのビルド (`-Werror`) と実機で確認する。**実際の Spotify との通信は未検証** (開発環境から Spotify に到達できないため)。
