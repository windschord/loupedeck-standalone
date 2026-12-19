# Spotify 操作 (Web API)

キー / ノブ / ボタンから **PC なしで** Spotify を操作する機能。[サービスレジストリ](SERVICES.md)の上に載るサービスの 1 つで、再生/一時停止、次/前の曲、音量、シャッフル、リピート、曲やプレイリストを指定した再生、再生デバイスの切り替えに対応し、**ノブはダイヤルモード (曲送り / プレイリスト / デバイス / 音量 / シーク) を押して切り替えて使える**。スクリプト (Berry) からは「再生中の曲」の取得と `spotify.cmd()` が使える。

> 試作 (`{"type":"spotify",...}` アクション型と `/api/spotify*`、`device_id` パラメータ) は未リリースだったため**廃止**した。アクションは `{"type":"service","service":"spotify",...}`、API は `/api/services*` に置き換わっている (互換の読み替えはない)。

## 概要と制限

* **この機器は音を出さない。** Spotify Web API で、アカウントの Spotify Connect デバイス (スマホ、PC のアプリ、スマートスピーカー等) を遠隔操作するだけ。操作対象は「再生中の (または直近に使った) アクティブなデバイス」。どのデバイスも起動していないと `NO_ACTIVE_DEVICE` になる (デバイスモードで切り替えれば、アクティブでなくても Connect に見えているデバイスへ移せる)。
* **Spotify Premium が必要。** Player 系エンドポイント (再生/停止/スキップ/音量等) は Premium アカウント専用 (Free では 403)。
* Developer アプリ ("Personal tier"、旧 Development Mode) は **アプリの所有者が Premium であること**が必要で、**利用できるユーザーは最大 5 人**。自分と家族用の個人利用を想定した範囲に収まる。
* スコープ: `user-read-playback-state user-modify-playback-state user-read-currently-playing playlist-read-private playlist-read-collaborative` (後ろ 2 つはプレイリストモードの一覧用)。**試作で連携済みの場合は、連携を解除して認可をやり直す** (スコープが増えたため)。
* 音量変更に対応しないデバイス (一部のスピーカー、TV 等) は音量操作が 403 になる。
* レート制限 (429) があるため、スクリプトでの `now_playing()` の連続呼び出しは 5 秒以上の間隔にする。ダイヤルは操作をまとめて送る (下記) ので回しても通信は増えすぎない。

## 仕組み

```
キー/ボタン → アクションワーカー ─ service アクション ─HTTPS→ api.spotify.com
ノブ (dial) → サービスタスク ── 状態機械でまとめて ───────HTTPS→ api.spotify.com
Berry (script タスク) ── spotify.now_playing / spotify.cmd ─HTTPS→ api.spotify.com
Web UI (連携タブ) ─ /api/services/spotify/… ─ 共通の認証モジュール ─HTTPS→ accounts.spotify.com
```

| ファイル | 役割 |
|---|---|
| `components/spotify/spotify_core.c` | ESP-IDF に依存しない純粋なロジック: op / モードのスキーマ表、URI / URL の正規化、音量・リピート・シークの計算、リクエスト本文の生成、応答 JSON (再生状態、プレイリスト一覧、デバイス一覧) の解析。ホストでテストする |
| `components/spotify/spotify.c` | サービスとして登録し、op の実行 (`exec`) とダイヤルのフック (`dial_*`) を実装。一覧のキャッシュ |
| `components/services/` | 認証 (PKCE)、NVS、HTTP、レジストリ、ダイヤルの状態機械 ([SERVICES.md](SERVICES.md)) |
| `components/script/script_mods.c`, `script_host_esp.c` | Berry の `spotify` モジュール |

`spotify_init()` は `app_main` で `services_init()` の後、`config_init()` の前に呼ぶ。

### 認可 (Authorization Code + PKCE)

Client Secret を機器に置かない PKCE を使う。Redirect URI は `https` かループバックの IP リテラルでなければ登録できず (`localhost` は不可)、機器は LAN 内の平文 http なので、**`http://127.0.0.1:8888/callback`** を登録し、リダイレクト先を開けないことを前提に **URL を貼り付ける**方式にしている。

1. Web UI の「連携」タブの Spotify カードで「認可を開始」。機器が `code_verifier` / `state` を乱数で作り (RAM のみ)、`code_challenge = BASE64URL(SHA256(verifier))` を付けた認可 URL を返す。
2. ブラウザで URL を開き Spotify にログインして許可する。
3. `127.0.0.1:8888` に飛ばされるが、PC では何も待ち受けていないので「接続できません」になる。**この時のアドレスバーの URL (`...?code=...&state=...`)** をコピーして Web UI に貼り付ける (`code` だけでも可。URL / `code=...&state=...` の形で貼る場合は `state` が必須で、照合に失敗すると拒否する。コード単体は PKCE が結び付けるので許可)。
4. 機器が `state` を照合し、`https://accounts.spotify.com/api/token` で `grant_type=authorization_code` のトークン交換を行い、refresh token を NVS に保存する。

### トークンの保存

| 項目 | 保存先 | API への出力 |
|---|---|---|
| refresh token | **NVS** (名前空間 `svc_spotify`、キー `refresh`)。`config.json` には入らない | しない |
| Client ID | **NVS** (名前空間 `svc_spotify`、キー `client_id`)。秘密ではないが、`config.json` を書き出し/貼り替えしても連携が消えないよう NVS に置いた | `GET /api/services` で返す |
| access token (1 時間) | RAM のみ。期限の 60 秒前に refresh token で更新 | しない |
| `code_verifier` / `state` | RAM のみ (30 分で失効。再起動で消えるので認可をやり直す) | しない |

* 更新時に refresh token が新しく返ってきた場合 (ローテーション) は NVS を更新する。
* NVS は暗号化していない。flash を物理的に読み出せる相手には読まれる (この機器全般の前提と同じ。README の「認証は未実装」も参照)。
* Client ID を変更する / 「連携を解除」すると refresh token を消す。解除してもアカウント側の許可は残るので、完全に取り消すには https://www.spotify.com/account/apps/ で削除する。
### スレッドとエラー処理

共通の方針は [SERVICES.md の「スレッドとロック」](SERVICES.md)。Spotify 固有の点:

* HTTP 応答: 200/202/204 = 成功。**401** = access token を更新して **1 回だけ**再試行。**404** `NO_ACTIVE_DEVICE` = 分かりやすい日本語のメッセージ。**403** = Premium でない / デバイスが非対応。**429** = 応答ヘッダー `Retry-After` (秒) を読んでメッセージに出し、**待たずに失敗**にする (ヘッダーが無い・日付形式のときは 0 秒と表示)。それ以外は HTTP ステータスと Spotify のメッセージ。
* 失敗の理由は `GET /api/services` の `status.last_error` (連携タブに表示) と ESP のログに残る。次に成功すると消える。ダイヤル操作の失敗は側画面に 3 秒 警告アイコン + `ERR` と出る。

## セットアップ

1. https://developer.spotify.com/dashboard でログインし (アプリ所有者は Premium)、**Create app**。
   * App name / description は任意。
   * **Redirect URIs** に `http://127.0.0.1:8888/callback` を追加 (`localhost` ではなく `127.0.0.1` の数値、末尾まで一字一句同じにする)。
   * **Which API/SDKs are you planning to use?** は **Web API** にチェック。
2. アプリの Settings から **Client ID** をコピーする (Client Secret は不要・使わない)。
3. 機器の Web UI (`http://loupedeck-standalone.local/`) → **連携**タブ → Spotify カードに Client ID を貼って「保存」。
4. 「認可を開始」→ 出てきたリンクを開き、Spotify にログインして「同意する」。
5. ブラウザがエラーになったら、アドレスバーの URL 全体をコピーして貼り付け、「連携を完了」。
6. 「動作テスト」の各ボタンで確認する (スマホなどで Spotify を一度再生してから)。
7. キー編集パネルの種類「サービス」(→ Spotify)、またはノブ編集パネルの「ダイヤル」で設定する。`config.json` に直接書いてもよい (下記)。

所有者以外のアカウントで使う場合は、Dashboard の **User Management** にそのアカウントのメールアドレスを追加しておく (最大 5 人。所有者本人は不要)。

## ノブのダイヤルモード

ノブ 1 つに複数のモードを順に割り当てる。**押し込み = 次のモード、回す = 現在のモードの操作。** 現在のモードは側画面にモード名と値で出る。状態は実行時のみ (再起動で先頭のモードに戻る)。

| モード (`mode`) | 回したとき | パラメータ |
|---|---|---|
| `track` 曲送り | 右 = 次の曲、左 = 前の曲。速く回すと正味の回数を 300ms ごとにまとめて送る (1 回に最大 5 曲) | |
| `playlist` プレイリスト | 回している間は一覧の名前を見るだけ (端は輪になる)。**最後に回してから 1 秒**止まるとそのプレイリストを再生する。押し込むと確定してから次のモードへ | `uris`: 固定のプレイリスト/アルバム (最大 8 件)。空なら自分のプレイリスト (先頭 100 件。20 件ずつ取得する)。一覧が空 (起動直後でネットワーク未接続など) のときは、回すと 3 秒以上あけて取得をやり直す |
| `device` デバイス | 同様に Connect デバイス (最大 10 台) の名前を見て、1 秒止まるとそのデバイスへ再生を移す | |
| `volume` 音量 | 1 目盛りで `step`% 上下。250ms ごとにまとめて 1 回送る | `step` 1..25 (既定 2) |
| `seek` シーク | 1 目盛りで `seconds` 秒進む/戻る。300ms ごとにまとめる | `seconds` 1..120 (既定 10) |

* `modes` の並び順がそのまま切り替えの順番。同じモードは 2 回置けない。1〜8 個。
* 一覧モードの一覧は、そのモードに入った時 (押し込みで切り替えた時) に取得する。取得中や一覧が空のときは回しても何も起きない。固定の `uris` ではプレイリストの名前だけ取得する (曲やアルバムは URI のまま)。
* 音量は 10 秒キャッシュした現在値を基準にする。10 秒以内に別端末で変えると次の目盛りが上書きする。キャッシュは連携の世代に結び付き、連携の解除・Client ID の変更・**再認可の成功**で無効になる (別アカウントの音量を使わない。通常のトークン更新では維持する)。

### 設定例 (ノブ 5)

```json
{ "index": 5,
  "dial": { "type": "service_dial", "service": "spotify",
            "modes": [ {"mode":"volume","step":2}, {"mode":"track"},
                       {"mode":"playlist","uris":["spotify:playlist:37i9dQZF1DXcBWIGoYBM5M","https://open.spotify.com/playlist/37i9dQZF1DX0XUsuxWHRQd"]},
                       {"mode":"device"}, {"mode":"seek","seconds":15} ] } }
```

`dial` を持つノブでは、そのノブの `cw` / `ccw` / `press` は使われない。

## アクション (キー / ボタン / ノブの回転・押し込み)

```json
{"type":"service","service":"spotify","op":"<op>", ...パラメータ}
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
| `play_track` | 指定した曲を再生 | `uri` (必須): `spotify:track:…`、`https://open.spotify.com/track/…` |
| `play_playlist` | プレイリスト/アルバムを再生 | `uri` (必須): `spotify:playlist:…` / `album:…` とその URL |
| `transfer_device` | 再生を別のデバイスへ移す | `device` (必須): デバイス名 (大文字小文字を区別せず完全一致、なければ部分一致) または ID |

* **URI / URL の正規化**: `spotify:<type>:<ID>`、`https://open.spotify.com/<type>/<ID>` (`?si=…` などのクエリ、`intl-ja/` のような地域、`embed/`、`user/<名前>/` が付いていても可)、旧形式 `spotify:user:<名前>:playlist:<ID>` を受け付け、保存の前に検証する。ID は英数字 22 文字。`play_track` は track、`play_playlist` は playlist / album (artist 等も可)。
* 検証は設定の保存時 (`PUT /api/config`) と `/api/actions/test` で行い、不正な `op`・範囲外の値・未知のキーは 400 になる。
* `volume_up` / `volume_down` は、キー/ノブの回転では step を指定して使う。ノブの回転に割り当てる用途にはダイヤルの `volume` モードの方が、まとめて送るので向いている。

### 設定例

```json
{
  "pages": [{
    "name": "Music",
    "keys": [
      { "index": 0, "bg": "#1DB954", "label": "Play", "action": {"type":"service","service":"spotify","op":"play_pause"} },
      { "index": 1, "bg": "#202020", "label": "Prev", "action": {"type":"service","service":"spotify","op":"prev"} },
      { "index": 2, "bg": "#202020", "label": "Next", "action": {"type":"service","service":"spotify","op":"next"} },
      { "index": 3, "bg": "#202020", "label": "Shuf", "action": {"type":"service","service":"spotify","op":"shuffle"} },
      { "index": 4, "bg": "#202020", "label": "Jazz", "action": {"type":"service","service":"spotify","op":"play_playlist","uri":"https://open.spotify.com/playlist/37i9dQZF1DXcBWIGoYBM5M?si=abc"} },
      { "index": 5, "bg": "#103010", "label": "Speaker", "action": {"type":"service","service":"spotify","op":"transfer_device","device":"Living Room"} }
    ],
    "knobs": [
      { "index": 5,
        "dial": { "type": "service_dial", "service": "spotify",
                  "modes": [ {"mode":"volume"}, {"mode":"track"}, {"mode":"playlist"}, {"mode":"device"} ] } }
    ],
    "buttons": [
      { "index": 0, "color": "#1DB954", "action": {"type":"service","service":"spotify","op":"play_pause"} },
      { "index": 1, "color": "#FFFFFF", "action": {"type":"service","service":"spotify","op":"prev"} },
      { "index": 2, "color": "#FFFFFF", "action": {"type":"service","service":"spotify","op":"next"} }
    ]
  }]
}
```

## Berry (スクリプト) から

`spotify` モジュール (`import` 不要。`ld`/`net` と同じくグローバルで見える)。

| 関数 | 説明 |
|---|---|
| `spotify.now_playing()` | 再生中の情報 `{"title","artist","device","is_playing","shuffle","repeat" [,"volume"]}`。アクティブなデバイスが無い/通信失敗は `nil` (失敗の理由は `spotify.error()`)。`volume` はデバイスが音量を返さないとき欠ける。曲名・アーティスト・デバイス名は UTF-8 で 95/95/47 バイトまで |
| `spotify.cmd(op [, int\|string])` | アクションと同じ `op` を実行して `bool` を返す。第 2 引数: `volume_set` は音量 (整数)、`volume_up/down` は step (整数)、`play_track` / `play_playlist` は URI/URL (文字列)、`transfer_device` はデバイス名/ID (文字列)。不正な `op` / 範囲外 / 型違いは `false` (引数の個数・型が根本的に違えば `type_error`)。整数の引数に実数 (`0.0` など) を渡すと `type_error`。15 秒の期限を過ぎると `false` (期限後に新しいリクエストは始めない。すでに送った操作は結果不明) |
| `spotify.error()` | 直近の呼び出しの失敗理由 (成功すると空文字) |

`net.http` と同様に **`script` タスク上で同期実行**される (HTTPS で 0.3〜1 秒、その間ほかのスクリプトイベントは待たされる)。かかった時間はハンドラの時間予算に数えず、監視タイマーの猶予も `net.http` と同じ (60 秒) まで延びる。ネットワーク用の 1 本のロックをタイムアウト付きで取り合うだけなのでデッドロックしない。ロックが 10 秒取れなければ `false`/`nil` になる。汎用の `svc.call` はまだない (Spotify 以外のサービスを足すときに検討)。

### 例: キー 0 に再生中の曲名を表示 (5 秒ごと)

```berry
# main.be
var last = nil                   # [テキスト, 再生中か] 変わらなければ再描画しない

def refresh()
  var np = spotify.now_playing()
  var text = np ? np['title'] : '(停止中)'
  var playing = np ? np['is_playing'] : false
  if last && last[0] == text && last[1] == playing return end   # 曲名が同じでも一時停止/再開で背景色が変わる
  last = [text, playing]
  ld.label(0, text)              # 47 バイトを超える分は切り捨て。日本語はフォントのアップロードが必要
  ld.bg(0, playing ? '#1DB954' : '#202020')
end

def on_tick() refresh() end
ld.tick(5000)                    # Spotify のレート制限のため 5 秒以上にする
refresh()
```

ノブ/キーの操作自体は `service` アクションやダイヤル (ワーカー/サービスタスクで実行) の方が、スクリプトタスクを塞がないので向いている。スクリプトは「表示」と、状態に応じた分岐が要る場合に使う。

## トラブルシューティング

| 症状 / `last_error` | 原因と対処 |
|---|---|
| `NO_ACTIVE_DEVICE` (404) | アクティブな Spotify デバイスが無い。スマホや PC の Spotify アプリで一度再生してから操作する。しばらく放置するとデバイスが非アクティブになる |
| 401 / 「認証に失敗しました」「連携が失効しました」 | refresh token が無効 (アカウント側で許可を取り消した、Client ID を変えた、など)。Web UI の連携タブで「連携を解除」→ 認可をやり直す。401 は自動で 1 回更新して再試行している |
| 403 「Premium が必要」 | Premium でないアカウント、またはそのデバイスが操作 (音量など) に非対応。Developer アプリの所有者が Premium でない場合も 403 |
| 429 | レート制限。`Retry-After` の秒数あけてから再実行。ノブを速く回しすぎない / スクリプトの `now_playing()` を間引く |
| 「コードが無効か期限切れです」 | 認可コードは 1 回限りで短時間のみ有効。「認可を開始」からやり直し、URL を貼る。別のブラウザで開いた古い URL を貼っていないか確認 |
| 「state が一致しません」 | 「認可を開始」を押し直した後に古い URL を貼った。最新のリンクで許可して貼り直す |
| `INVALID_CLIENT` / 「Client ID が正しくない」 | Client ID の貼り間違い。または Dashboard の Redirect URI が `http://127.0.0.1:8888/callback` と完全一致していない |
| `Spotify に接続できません` | ネットワーク (DNS / ルーター) か TLS。機器は証明書バンドルで検証する。`https://` のアクション (`http` タイプ) が通るか確認。時計: ファームウェアは SNTP を使っていない。証明書の有効期限の検査は mbedTLS の設定 (`CONFIG_MBEDTLS_HAVE_TIME_DATE`) に依存し、検査が有効で時刻が大きくずれていると TLS が失敗する可能性がある (未確認) |
| 音量が変わらない | デバイスが音量変更に非対応 (403)、または 10 秒以内の別端末での変更が上書きされた (上の「音量の動かし方」) |
| `別のリクエストが処理中` | 前のリクエスト (通信が遅い) がまだ終わっていない。しばらくして再試行 |
| プレイリスト / デバイスを回しても何も起きない | 一覧がまだ取得できていない (連携できていない、`NO_ACTIVE_DEVICE`、スコープ不足)。試作で連携済みなら連携を解除して認可をやり直す (`playlist-read-*` が必要)。連携タブの「直近のエラー」を見る |
| ダイヤルの側画面に警告アイコンと `ERR` | その操作が失敗した。理由は連携タブの「直近のエラー」とログ |

## テスト

* `components/spotify/test/run_host_test.sh` (ASan+UBSan、`-Wall -Wextra -Werror`): URI / URL の正規化 (各形式、クエリ、地域、旧形式、不正な ID)、音量・リピート・シークの計算、リクエスト本文、応答 JSON の解析 (再生状態の null の音量・エピソード・UTF-8 の切り詰め、プレイリスト一覧、デバイス一覧とデバイス検索)、スキーマ表の整合 (`svc_def_check`)。
* PKCE / OAuth ヘルパ (RFC 7636 付録 B のベクタ等) とダイヤル状態機械は共通側の `components/services/test` で検証する。
* Berry の `spotify` モジュールはスタブのホストで `host_smoke` / `host_hardening` が検証する。Web UI のフォームとダイヤルエディタの変換は `components/webui/test/test_action_form.js`。

`spotify.c` / `services.c` / `svc_task.c` (NVS、`esp_http_client`、PSA、FreeRTOS) と Web UI のハンドラはホストでは実行できず、ファームウェアのビルド (`-Werror`) と実機で確認する。**実際の Spotify との通信は未検証** (開発環境から Spotify に到達できないため)。既知の割り切り: プレイリストモードの現在位置は再生中のコンテキストからは決めず先頭から始まる / 取得するプレイリストは先頭 50 件。
