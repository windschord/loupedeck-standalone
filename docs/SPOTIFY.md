# Spotify 操作 (Web API)

キー / ノブから **PC なしで** Spotify を操作する機能。[サービスレジストリ](SERVICES.md)の上に載るサービスの 1 つで、再生/一時停止、次/前の曲、音量、シャッフル、リピート、曲やプレイリストを指定した再生、再生デバイスの切り替えに対応し、**ノブにはダイヤルモード (曲送り / プレイリスト / プレイリストの曲 / デバイス / 音量 / シーク) を割り当て、プレイリスト・曲・デバイスは回して選び、押して決める**。スクリプト (Berry) からは「再生中の曲」の取得と `spotify.cmd()` が使える。さらに、**再生中のジャケット画像・アイコン表示のキー・曲リストのページ**で「今何が流れているか」を文字ではなく絵で見せられる (下記「ジャケット・アイコン・曲リスト」)。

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
キー → アクションワーカー ─ service アクション ─HTTPS→ api.spotify.com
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

`spotify_init()` (登録のみ) は `app_main` で `services_init()` の後、`config_init()` の前に呼ぶ。ワーカー (now-playing の取得、曲リストのページ送り) は `config_init()` の成功後に `spotify_start()` で起動する。

### 認可 (Authorization Code + PKCE)

Client Secret を機器に置かない PKCE を使う。Redirect URI は `https` かループバックの IP リテラルでなければ登録できず (`localhost` は不可)、機器は LAN 内の平文 http なので、**`http://127.0.0.1:8888/callback`** を登録し、リダイレクト先を開けないことを前提に **URL を貼り付ける**方式にしている。

1. Web UI の「連携」タブの Spotify カードで「認可を開始」。機器が `code_verifier` / `state` を乱数で作り (RAM のみ)、`code_challenge = BASE64URL(SHA256(verifier))` を付けた認可 URL を返す。
2. ブラウザで URL を開き Spotify にログインして許可する。
3. `127.0.0.1:8888` に飛ばされるが、PC では何も待ち受けていないので「接続できません」になる。**この時のアドレスバーの URL (`...?code=...&state=...`)** をコピーして Web UI に貼り付ける (`code` だけでも可。URL / `code=...&state=...` の形で貼る場合は `state` が必須で、照合に失敗すると拒否する。コード単体は PKCE が結び付けるので許可)。
4. 機器が `state` を照合し、`https://accounts.spotify.com/api/token` で `grant_type=authorization_code` のトークン交換を行い、refresh token を NVS に保存する。

この方式を続ける理由と、採らなかった案は、下の「使い方の決定」にある (REQ-0044)。

Spotify の許可は、許可した時から **6 か月**で切れ、使い続けても延びない ([Spotify の告知](https://developer.spotify.com/blog/2026-06-18-refresh-token-expiration))。切れたら、この手順をもう一度行う。

### トークンの保存

| 項目 | 保存先 | API への出力 |
|---|---|---|
| refresh token | **NVS** (名前空間 `svc_spotify`、キー `refresh`)。`config.json` には入らない | しない |
| Client ID | **NVS** (名前空間 `svc_spotify`、キー `client_id`)。秘密ではないが、`config.json` を書き出し/貼り替えしても連携が消えないよう NVS に置いた | `GET /api/services` で返す |
| access token (1 時間) | RAM のみ。期限の 60 秒前に refresh token で更新 | しない |
| `code_verifier` / `state` | RAM のみ (30 分で失効。再起動で消えるので認可をやり直す) | しない |

* 更新時に refresh token が新しく返ってきた場合 (ローテーション) は NVS を更新する。
* NVS は暗号化していない。内蔵フラッシュを物理的に読み出せる相手には読まれる (この機器全般の前提と同じ)。抜けて読める SD カードには置かない。
* Client ID を変更する / 「連携を解除」すると refresh token を消す。解除してもアカウント側の許可は残るので、完全に取り消すには https://www.spotify.com/account/apps/ で削除する。
### スレッドとエラー処理

共通の方針は [SERVICES.md の「スレッドとロック」](SERVICES.md)。Spotify 固有の点:

* HTTP 応答: 200/202/204 = 成功。**401** = access token を更新して **1 回だけ**再試行。**404** `NO_ACTIVE_DEVICE` = 分かりやすい日本語のメッセージ。**403** = Premium でない / デバイスが非対応。**429** = 応答ヘッダー `Retry-After` (秒) を読んでメッセージに出し、**待たずに失敗**にする (ヘッダーが無い・日付形式のときは 0 秒と表示)。それ以外は HTTP ステータスと Spotify のメッセージ。
* 失敗の理由は `GET /api/services` の `status.last_error` (連携タブに表示) と ESP のログに残る。次に成功すると消える。ダイヤル操作の失敗は側画面に 3 秒 警告アイコン + `ERR` と出る。

## 使い方の決定

ノブとキーで選んで聴くための仕様の決定。要求は `docs/requirements/` にあり、**まだ動かないものは状態が `draft`** になっている。動くようになったら `active` に変え、使い方をこの文書の各節に書く。

| 決めたこと | 決めた人 | 要求 | 採らなかった案と理由 |
|---|---|---|---|
| ノブでプレイリストと曲を、ジャケットを見ながら選び、押すと再生する | 所有者 (2026-12-24) | REQ-0046, 0047 | キーに大きなジャケットを常に出す案、プレイリストを常に並べる案など。照明などのほかのキーと同じ画面で使える形を選んだ |
| 再生先も同じように押して決める。候補は 5 秒さわらないと取り消す (値は仮) | 開発側の案。所有者の確認はまだない | REQ-0046 | 回すのを止めると自動で決まる案。眺めているだけで曲や再生先が変わる |
| 選べる曲は先頭から 200 曲まで (値は仮)。同じページのノブどうしだけを組にする。今の項目が分からない時は、右へ回すと先頭から、分かる時はその隣から始まる | 開発側の案。所有者の確認はまだない | REQ-0047 | 全部の曲を先に読む案。長いプレイリストで待ち時間と問い合わせが増える |
| ノブの役割もキーの位置も、利用者が任意の場所に置ける。見本の配置 (右の 3 つのノブと下の 1 段) は、Web UI でまとめて置く時の最初の値にだけ使う | 所有者 (2026-12-24) | REQ-0045 | 決まった場所に固定する案。使いやすい場所は人によって違う |
| 音量のノブを押すと再生 / 一時停止。役割が 1 つのノブなら、どのアクションでも押し込みに置ける | 音量のノブは所有者 (2026-12-24)。どのノブとアクションにも広げたことと、2 秒以上遅れた押し込みを捨てること (値は仮) は開発側の案で、所有者の確認はまだない | REQ-0049 | 役割が 1 つでも押し込みを使わない案。空いている操作が無駄になる |
| ノブの横の画面に、プレイリストか曲のジャケットを**常に**出す。まだ選んでいない時は一覧の先頭のプレイリストを出す。候補の間は `Press` と出す | 所有者 (2026-12-24、常に出すことは 2026-12-26)。`Press` という文言と、再生中のプレイリストを優先することは開発側の案で、所有者の確認はまだない | REQ-0050 | 名前だけを出す案。名前で思い出せないと選べない。回している間だけ出す案。普段は何のノブか分からない |
| 選んでいる間も、キーの表示と動作を変えない。候補は回しているノブの横だけに出す | 所有者 (2026-12-26、実機で試して) | REQ-0048 | 同じページの Spotify のキーに候補を並べる案 (2026-12-25 に試すと決めて、実機に入れた)。再生や停止のキーがジャケットに替わり、どのキーが何をするのか分からなくなった |
| ジャケットは切らずに、全体が入る大きさに縮める。プレイリストのキーには、そのジャケットを常に出す | 所有者 (2026-12-26、実機で試して) | REQ-0051 | キー全面に出す案。大きいが、本体の縁に四辺が隠れる |
| 連携は、許可した後の URL を貼り付ける方式のまま。中継ページは現時点では公開しない | 所有者 (2026-12-24) | REQ-0044 | 許可コードを機器へ渡すだけの中継ページを公開する案。貼り付ける操作は無くなるが、誰でも開けるページが連携の経路に入り、改ざんや転送先の取り違えが連携の安全に関わるようになる |

### Spotify の決まりから来る制約

* Spotify が作ったプレイリストや、公開されていないほかの人のプレイリストなどは、**曲の一覧を取得できない**ことがある ([Get Playlist Items](https://developer.spotify.com/documentation/web-api/reference/get-playlists-items))。2026 年 2 月に告知された「利用者のものだけ」という制限は、[2026 年 12 月に訂正された](https://developer.spotify.com/personal/documentation/web-api/references/changes/december-2026)。
* ジャケットに文字や操作を重ねない、切り抜かない、角を丸める、Spotify のロゴを添える、という決まりがある ([Design & Branding Guidelines](https://developer.spotify.com/documentation/design))。キーとノブの横の画面は、重ねない・切り抜かない・角を丸める、の 3 つに合わせてある (ロゴを出す場所はまだ無い)。
* 問い合わせの回数の上限は開発者アカウント単位で、回数は公開されていない ([告知](https://developer.spotify.com/blog/2026-07-23-web-api-quota-updates))。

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

## ジャケット・アイコン・曲リスト

「今何が流れているか」を、文字ではなくジャケット画像とアイコンで見せる機能 (すべて**設定は `service` アクションだけ**で、新しい設定項目はない)。実機で見た目は未確認 (開発環境にデバイスも Spotify もないため)。ビルドと純粋ロジックのホストテストのみ。

### 1. キーにジャケット (`now_playing`)

```json
{ "index": 0, "action": {"type":"service","service":"spotify","op":"now_playing","caption":"title"} }
```

* 再生中の曲のジャケットを、**全体が見える大きさ**で出す (下の「ジャケットの大きさ」)。曲が変わる (アルバムが変わる) までは同じ画像を使い回し、再取得しない。曲名 / アーティスト名は `caption` でジャケットの**下に** 1 行で出す (長ければ `...`)。
* 何も再生していない / ジャケットが取れていない間は ♪ のアイコンになる。ジャケットはバックグラウンドで取得し、届き次第キーが更新される (数秒かかることがある)。
* キーのラベル (`label`) を設定すると、その文字が `caption` の代わりに下に出る (**ユーザーが書いたラベルが常に優先**)。
* キーを押すと再生 / 一時停止 (`play_pause`)。

### 2. コントロールキーを自動でアイコン表示

`play_pause` / `play` / `pause` / `next` / `prev` / `shuffle` / `repeat` / `volume_up` / `volume_down` / `volume_set` / `play_track` / `play_playlist` / `transfer_device` / `track_list_page` のキーは、**キーに `label` も `icon` も書かなければ**自動でアイコンになる。`label` か `icon` を書くとこれまでどおりその表示になる (自動アイコンは出ない)。背景色 `bg` はそのまま効く。

| op | アイコン |
|---|---|
| `play_pause` | 再生中は ⏸、そうでなければ ▶ (状態に追従) |
| `play` / `pause` | ▶ / ⏸ |
| `next` / `prev` | ⏭ / ⏮ |
| `shuffle` | 🔀: オンは**緑**、オフは**灰色** (状態に追従) |
| `repeat` | 🔁: リピートありは**緑** (1 曲リピートは `1` の文字つき)、なしは**灰色** |
| `volume_up` / `volume_down` / `volume_set` | 音量アイコン (大 / 小 / 小) |
| `play_track` / `play_playlist` / `track_list_page` / `transfer_device` | ♪ / 一覧 / 一覧 / 無線 |

アイコンは LVGL 内蔵のシンボルで、**ユーザー TTF が無くても必ず描ける** (豆腐にならない)。色は、緑 (#1DB954) / 灰色以外の時はキーの `label_color` (既定は白)。

```json
{ "pages": [{ "name": "Music", "keys": [
  { "index": 0, "action": {"type":"service","service":"spotify","op":"now_playing","caption":"title"} },
  { "index": 4, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"prev"} },
  { "index": 5, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"play_pause"} },
  { "index": 6, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"next"} },
  { "index": 7, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"shuffle"} },
  { "index": 8, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"repeat"} },
  { "index": 9, "bg": "#202020", "label": "Vol+", "action": {"type":"service","service":"spotify","op":"volume_up","step":5} },
  { "index": 11, "bg": "#202020", "action": {"type":"service","service":"spotify","op":"track_list_page"} }
] }] }
```

(キー 9 は `label` を書いているのでアイコンにならず "Vol+" のまま。)

### 3. 側画面に曲名とアーティスト

ノブのダイヤルの **`track` モード** (曲送り) の側画面に、曲名とアーティスト名 (`曲名 - アーティスト`、全角 18 文字で切り、側画面の折り返し・`...` の規則に従う) を出す。曲が変わると (自分の操作でも、スマホなど別の端末の操作でも) 数秒以内に更新される。日本語はユーザー TTF が必要で、無い場合は描けない文字を取り除く (従来どおり。全部描けない行は `~`)。

### 4. 曲リストのページ (`track_list_page`)

```json
{ "index": 11, "action": {"type":"service","service":"spotify","op":"track_list_page"} }
{ "index": 10, "action": {"type":"service","service":"spotify","op":"track_list_page","uri":"spotify:playlist:37i9dQZF1DXcBWIGoYBM5M"} }
```

押すと、そのページの 12 個のキーが**曲リストの画面に切り替わる** (設定には現れない実行時だけの仮想ページ。新しい種類のページ設定は作らず、既存のページ機構にも触らない)。

| キー (Loupedeck Live の 0〜11) | 内容 |
|---|---|
| 0〜10 | 曲 (最大 11 曲): ジャケット + その下に曲名 (1 行)。**再生中の曲は緑の文字** |
| 11 (右下) | **戻る** (◀ と `2/5` のようなページ表示)。押すと元のキーに戻る |
| 曲のキーを押す | その曲を**そのリスト (コンテキスト) の中で**再生する (`PUT /me/player/play` に `context_uri` + `offset.uri`)。失敗するとそのキーに 3 秒 ⚠ が出る |
| ノブを回す (どのノブでも) | **ページ送り** (右 = 次のページ、左 = 前、端は輪になる)。11 曲ずつ取得する |

* リストの元は、`uri` を書けばそのプレイリスト / アルバム、書かなければ**今再生中のコンテキスト**。プレイリストは `GET /playlists/{id}/tracks?limit=11&offset=N&fields=…`、アルバムは `GET /albums/{id}/tracks` (+ ジャケット用に `GET /albums/{id}?fields=images`)。応答は `fields` で絞る。**アーティストページ・「お気に入りの曲」・ポッドキャストは対象外** (押すと「再生中のプレイリスト / アルバムがありません」)。Spotify 側が `/tracks` を `/items` に改名した場合 (応答の項目名も `track` → `item`) に備え、`/tracks` が 403/404 になったら `/items` を自動で試す。
* 曲リストの間は、そのページのほかのキー (設定したアクション) は**反応しない**。ノブの `dial` も回転はページ送りに取られる (押し込みの動きは下の「ノブのダイヤルモード」のとおりで、曲リストの間も変わらない)。キーを開いたページから別のページへ切り替えた、または設定を保存し直した場合は、曲リストが閉じて元のページに戻る。
* ジャケットはリストの曲ごとに取得するので、開いた直後は曲名と ♪ だけで、ジャケットが順に届いて埋まる (1 枚 1 秒前後)。同じアルバムの曲やすでに取得した画像は再取得しない。
* **Live の 12 キー前提** (Live S の 15 キーでは 12〜14 番のキーは黒のまま)。

### 5. ノブの横の画面のジャケット (REQ-0050)

設定は要らない。`playlist` / `song` / `track` のノブなら、どの位置でも横の画面に出る。

* 選んでいる間は候補のジャケットと名前を出す。
* 選んでいない時も**常に**出す。`song` と `track` は再生中の曲。`playlist` は、再生中のプレイリスト (一覧に無いものも出す)、無ければこの機器で最後に選んだもの、それも無ければ一覧の先頭。
* `playlist` のノブが表示中のページにあれば、回さなくても一覧を読む (画像の URL は 1 日以内に切れるので、6 時間ごとに読み直す。選んでいる間は読み直さない)。
* まだ決めていない候補には、いちばん下に `Press` の帯が付く。
* 回して 0.25 秒止まった所のジャケットを先に取得する。届くまでの 1 秒前後は、灰色の四角に ♪ が出る。
* 役割が 2 つ以上のノブでは、名前の前に今の役割の印を付ける (どの役割かが分かるように)。
* 内蔵アイコンを設定したノブでも、ジャケットがある時はジャケットが勝つ (アイコンは音量など、絵の無い時に出る)。
* 日本語の名前を出すには、ほかの表示と同じくユーザー TTF が要る。
* 選んでいる間も、キーの表示と動きは変わらない (REQ-0048)。

### 6. プレイリストのキーのジャケット (REQ-0051)

設定は要らない。`play_playlist` のキーには、そのプレイリスト (かアルバム) のジャケットが常に出る。

* キーの `label` は、ジャケットの**下に** 1 行で出る。`icon` を設定したキーでは、そのアイコンが勝つ。
* ジャケットを取得できるまで、または取得できない時は、設定どおりの表示 (ラベル、無ければ ▶) のまま。
* 画像の場所は `GET /playlists/{id}` (アルバムは `GET /albums/{id}`) で調べる。Web API が返さない時 (Spotify が作ったプレイリストなど) は、公開の [oEmbed](https://developer.spotify.com/documentation/embeds/reference/oembed) に、トークンを付けずに尋ねる。表示中のページのキーだけを 1 つずつ調べ、6 時間は覚えておく (96 件まで)。取れなかった時は 10 分後にもう一度試す。`429` の時は、`Retry-After` の間、一覧と画像の問い合わせを全部休む。
* PC エージェントがそのキーに出している絵は、ジャケットに勝つ。

### ジャケットの大きさ

本体の縁は、画面の端を隠す。実機の写真から測ると、キーは四辺の約 5 ドット、ノブの横の画面は左右の約 6 ドットと、上端の約 7 ドット、下端の約 5 ドットが見えない。そこで、見える範囲に全体が入る大きさにしている (値は `components/render/include/render.h` にある)。

| 場所 | 大きさ |
|---|---|
| キー (下に名前がある) | 56x56 |
| キー (名前が無い) | 76x76 |
| ノブの横の画面 | 44x44 |

正方形でない画像は、縦横の比を変えずに収め、余った所は黒になる。

### ジャケット画像の取り込み (仕組み)

1. `GET /me/player` の `item.album.images[]`、プレイリストの `images[]`、曲の一覧の `album.images[]` から、**キーに足りる最小の画像** (幅 90px 以上で最小、普通は 300px の JPEG) を選ぶ。
2. `https://i.scdn.co/...` (プレイリストの画像は別のホストのこともある) を HTTPS で取得する。トークンは付けず、証明書バンドルで検証、1 枚 **256 KB まで** (自分で設定したプレイリストの画像は 640px の 1 枚だけのことがある)、15 秒の期限、Spotify の io ロック (1 度に 1 リクエスト) の中で取得する。
3. JPEG をデコードする。`esp_jpeg` (tjpgd。managed component `espressif/esp_jpeg ~1.3.0`) で、キーに足りる範囲で一番小さくなる縮小率 (1/1〜1/8) で RGB565 にし、**切らずに、全体が 90x90 に入るように縮小**する (箱型フィルタ)。描く時に、場所に合わせてもう一度縮める。**プログレッシブ JPEG は非対応** (tjpgd の制限。Spotify のジャケットは通常ベースライン)。IDF のハードウェア JPEG デコーダ (`esp_driver_jpeg`) は使っていない: 出力の幅・高さの 16 アライメントとバッファ配置の制約、RGB の並び順を実機なしで確かめられないため。ジャケットは 300px 前後で、tjpgd でも十分速い。
4. 結果は **PSRAM に最大 40 枚** (90x90x2 = 16 KB ずつ、LRU) キャッシュする。キーは画像 URL なので、同じアルバムの次の曲では取得しない。取得・デコードに失敗した URL は 1 分間は再試行しない。
5. 取得はバックグラウンドのタスク (`svc_img`, 8 KB) で行い、キー描画 (UI タスク) や USB の受信をブロックしない。

### 再生状態のポーリング

ジャケット・状態に追従するアイコンと状態の表示・`track` / `song` / `playlist` / `volume` ダイヤル・曲リストは、`GET /me/player` を**表示に必要な間だけ**読む。

* 対象: 表示中のページに、状態が絵に出るキー (`now_playing` / `play_pause` / `shuffle` / `repeat`) か `track` / `song` / `playlist` / `volume` モードのダイヤルがある、または曲リストを開いている。**どれも無ければ一切ポーリングしない**。
* 間隔: **5 秒**。自分の操作 (キー・ダイヤル・曲リスト) の直後は **0.7 秒後に 1 回**追加で読む (Spotify は直後は古い状態を返すため)。操作した瞬間は、再生/一時停止・シャッフル・リピートを**予想した状態に先に更新**して表示する (ポーリングで確定)。
* 失敗が続くと 5 → 10 → 20 → 40 → 60 秒と間隔を延ばす。**429 は `Retry-After` の秒数 (最大 300 秒、ヘッダが無ければ 30 秒) の間は読まない**。ほかの操作が実行中 (io ロックが 0.3 秒取れない) のときは待たずに少し後に再試行する。
* 最後に取得できた時から 30 秒を過ぎるか、次に読めるのがその後になる時 (長い `Retry-After` など) と、機器が IP アドレスを失った時は、最後の状態を表示しない (オン・オフを切り替えるキーは `--`、音量はバーなし、ジャケットは ♪)。次に取得できた時に戻る。
* 専用のワーカータスク (`sp_worker`、10 KB) で実行する。USB の受信・描画には触れず、変化があった時だけ再描画を要求する (描画は署名が変わったキーだけ)。連携していない、または Client ID 未設定のときは何もしない。
* 起動時は IP を取得するまで、ポーリング・トークン更新・ジャケット画像の取得・ダイヤルの取得をしない (エラーもログも出ない)。IP を取得するとすぐにポーリングする。

### 制限

* 実機・実際の Spotify での表示は未確認 (ホストでは純粋なロジックだけをテスト: ジャケット URL の選択、JSON、レイアウト・ページ送り、アイコンの選択、キャッシュのキー、縮小、ポーリングの間隔・Retry-After)。tjpgd の RGB565 の並びは `swap_color_bytes = 0` (リトルエンディアンの RGB565) を想定している。色が赤青反転して見えたら `components/services/svc_img.c` の `esp_jpeg_image_cfg_t.flags.swap_color_bytes` の問題。
* 曲リストは 1 ページ 11 曲固定。プレイリストの途中のローカルファイル・削除された曲は飛ばす (そのページの曲数が減る)。同じ曲が複数回あるプレイリストでは、押した曲の最初の出現位置から再生される (`offset.uri` の仕様)。
* 画像は最大 40 枚 (キー 12 とノブ 6 のページが 2 つ分)。ジャケットのダウンロードは 1 枚ずつ。
* キーのラベルを日本語にするには従来どおりユーザー TTF が必要 (曲名のキャプションも、描けない文字は取り除かれる)。

## ノブのダイヤルモード

どのノブにも、モードを 1 つ以上割り当てられる。**回す = 現在のモードの操作。** 現在のモードは側画面にモードの記号と値で出る。状態は実行時のみ (再起動で先頭のモードに戻る)。

| モード (`mode`) | 回したとき | パラメータ |
|---|---|---|
| `track` 曲送り | 右 = 次の曲、左 = 前の曲。速く回すと正味の回数を 300ms ごとにまとめて送る (1 回に最大 5 曲) | |
| `playlist` プレイリスト | 回すと一覧の名前を順に見る (端は輪になる)。**押すとそのプレイリストを再生する**。回しただけでは何も変わらず、5 秒さわらないと元の表示に戻る | `uris`: 固定のプレイリスト/アルバム (最大 8 件)。空なら自分のプレイリスト (先頭 100 件。20 件ずつ取得する)。一覧が空 (起動直後でネットワーク未接続など) のときは、回すと 3 秒以上あけて取得をやり直す |
| `song` プレイリストの曲 | プレイリストの中の曲を 1 曲ずつ見て、押すとその曲から再生し、そのプレイリストの続きへ進む。対象は「曲を選ぶノブ」のとおり | |
| `device` デバイス | 同様に Connect デバイス (最大 10 台) の名前を見て、押すとそのデバイスへ再生を移す | |
| `volume` 音量 | 1 目盛りで `step`% 上下。250ms ごとにまとめて 1 回送る | `step` 1..25 (既定 2) |
| `seek` シーク | 1 目盛りで `seconds` 秒進む/戻る。300ms ごとにまとめる | `seconds` 1..120 (既定 10) |

* **押し込み**: 候補を選んでいる時は、その候補に決める。候補が無い時は、モードが 2 つ以上なら次のモードに切り替わり、1 つだけならノブの `press` のアクションが動く (例: 音量のノブを押すと再生 / 一時停止)。詳しい順番は [SERVICES.md](SERVICES.md#ダイヤルモード)。
* 決めるのに失敗すると側画面に `ERR` が 3 秒出る。候補は残っているので、もう一度押すとやり直せる。
* `modes` の並び順がそのまま切り替えの順番。同じモードは 2 回置けない。1〜8 個。
* 一覧モードの一覧は、そのモードに入った時 (押し込みで切り替えた時) に取得する。モードが 1 つだけのノブは、起動時と、候補が無い時に押した時に取得する (`press` のアクションがあるノブでは、前の取得から 1 分たっている時だけ)。取得中や一覧が空のときは回しても何も起きない。固定の `uris` では、名前とジャケットをバックグラウンドで調べる (届くまで、名前の代わりに `List 2` のような番号が出る)。
* 音量は 10 秒キャッシュした現在値を基準にする。10 秒以内に別端末で変えると次の目盛りが上書きする。キャッシュは連携の世代に結び付き、連携の解除・Client ID の変更・**再認可の成功**で無効になる (別アカウントの音量を使わない。通常のトークン更新では維持する)。

### 曲を選ぶノブ (`song`)

* **対象のプレイリスト**: 同じページの別のノブが `playlist` の候補を表示していれば、その候補。無ければ、再生中のプレイリストかアルバム。`playlist` のノブを押さなくても、回して候補を出したまま、`song` のノブで中の曲を選べる。2 つのノブはどの位置に置いてもよい。
* 曲を選んでいる間は、プレイリストの候補も残る。プレイリストのノブを回し直すと、曲の候補は消える。どちらかを押して決めると、両方の選択が終わる。1 つのノブに `playlist` と `song` を両方割り当てた時は、再生中のプレイリストの曲を選ぶ。
* 最初の 1 目盛りで曲の一覧を取得する。その間は `Loading` と出る (`Loading` の間に押しても、まだ見えていない曲には決まらない)。同じプレイリストの一覧は 5 分間使い回す。20 曲ずつ取得し、終わりから 10 曲以内に近づくと続きを裏で読み足す。選べるのは**先頭から 200 曲まで**。読み足しが済む前に端を越えると、読めている範囲の中で輪になる。
* **曲の一覧を取得できないプレイリスト** (Spotify が作ったものなど。「Spotify の決まりから来る制約」を参照) では、`No song list` と出て、押すとそのプレイリストを最初から再生する。
* 再生中のプレイリストが無い時 (お気に入りの曲を再生中など) や、先頭の 60 件に再生できる曲が 1 つも無い時は `ERR` と出る。理由は連携タブの「直近のエラー」にある。
* 同じ曲がプレイリストに 2 回以上入っている時は、最初の位置から再生する。
* 再生中の曲が一覧に見つかればその隣から、見つからなければ (読めている範囲より後ろの時も) 右へ回すと先頭から、左へ回すと読めている末尾から始まる。
* 一覧の取得に失敗すると `ERR` と出て、3 秒 (回数の上限を超えた時は Spotify の指定した時間、最大 300 秒。指定が無ければ 30 秒) は取得し直さない。
* アーティストや番組は曲の一覧を作れないので、曲の一覧を取得できないプレイリストと同じ動きになる。
* 候補を選んでいない時は、再生中の曲のジャケットと、曲名・アーティスト名を出す。

```json
{ "index": 4, "dial": { "type": "service_dial", "service": "spotify", "modes": [ {"mode":"playlist"} ] } },
{ "index": 5, "dial": { "type": "service_dial", "service": "spotify", "modes": [ {"mode":"song"} ] } }
```

### 設定例 (ノブ 5)

```json
{ "index": 5,
  "dial": { "type": "service_dial", "service": "spotify",
            "modes": [ {"mode":"volume","step":2}, {"mode":"track"},
                       {"mode":"playlist","uris":["spotify:playlist:37i9dQZF1DXcBWIGoYBM5M","https://open.spotify.com/playlist/37i9dQZF1DX0XUsuxWHRQd"]},
                       {"mode":"device"}, {"mode":"seek","seconds":15} ] } }
```

音量だけを割り当て、押すと再生 / 一時停止にする例 (ノブ 2):

```json
{ "index": 2,
  "dial": { "type": "service_dial", "service": "spotify", "modes": [ {"mode":"volume","step":2} ] },
  "press": { "type": "service", "service": "spotify", "op": "play_pause" } }
```

`dial` を持つノブでは、そのノブの `cw` / `ccw` は使われない。`press` は、モードが 1 つだけのときに使われる。

## アクション (キー / ノブの回転・押し込み)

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
| `now_playing` | 再生中の曲の**ジャケット**をキーに表示する (押すと `play_pause`)。表示専用に使うなら押しても害のない `play_pause` のままでよい | `caption` (省略可): `none` (既定) / `title` / `artist`。ジャケットの下に曲名かアーティスト名を重ねる |
| `track_list_page` | **曲リストのページ**を開く (再生中のプレイリスト / アルバムの曲をキーに並べる) | `uri` (省略可): 再生中ではなく、このプレイリスト / アルバムの曲を並べる |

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
| `Spotify に接続できません` | ネットワーク (DNS / ルーター) か TLS。機器は証明書バンドルで検証する。`https://` のアクション (`http` タイプ) が通るか確認。時計: 起動後に SNTP (`pool.ntp.org`) で合わせる。証明書の有効期限の検査は mbedTLS の設定 (`CONFIG_MBEDTLS_HAVE_TIME_DATE`) に依存し、検査が有効で、SNTP に届かず時刻が合っていないと TLS が失敗する可能性がある (未確認) |
| 音量が変わらない | デバイスが音量変更に非対応 (403)、または 10 秒以内の別端末での変更が上書きされた (上の「音量の動かし方」) |
| `別のリクエストが処理中` | 前のリクエスト (通信が遅い) がまだ終わっていない。しばらくして再試行 |
| プレイリスト / デバイスを回しても何も起きない | 一覧がまだ取得できていない (連携できていない、`NO_ACTIVE_DEVICE`、スコープ不足)。試作で連携済みなら連携を解除して認可をやり直す (`playlist-read-*` が必要)。連携タブの「直近のエラー」を見る |
| ダイヤルの側画面に警告アイコンと `ERR` | その操作が失敗した。理由は連携タブの「直近のエラー」とログ |

## テスト

* `components/spotify/test/run_host_test.sh` (ASan+UBSan、`-Wall -Wextra -Werror`): URI / URL の正規化 (各形式、クエリ、地域、旧形式、不正な ID)、音量・リピート・シークの計算、リクエスト本文、応答 JSON の解析 (再生状態の null の音量・エピソード・UTF-8 の切り詰め、プレイリスト一覧、デバイス一覧とデバイス検索)、スキーマ表の整合 (`svc_def_check`)。
* `components/spotify/test/test_spotify_view_core.c` (同じスクリプト、ASan+UBSan): コントロールキーのアイコン選択 (状態追従、シャッフル / リピートの色)、キャプション、曲リストのレイアウトとページ送り (キーの役割、ページ数、輪)、トラック一覧 JSON の解析 (`track` / `item`、削除・ローカル、エピソード、アルバム)、リクエスト URL と `context_uri + offset.uri` の本文、ポーリングの間隔・失敗時の延長・`Retry-After`・操作後の追加ポーリング。`test_spotify_core.c` はジャケット画像の選択 (幅 90px 以上で最小 / 無ければ最大) と `GET /me/player` の `item.album.images` / `context.uri` の解析も検証する。
* ジャケットのキャッシュキー・LRU・縮小 (全体を収める + 箱型フィルタ)・デコード縮小率の選択は `components/services/test/test_svc_img_core.c`。
* PKCE / OAuth ヘルパ (RFC 7636 付録 B のベクタ等) とダイヤル状態機械は共通側の `components/services/test` で検証する。
* Berry の `spotify` モジュールはスタブのホストで `host_smoke` / `host_hardening` が検証する。Web UI のフォームとダイヤルエディタの変換は `components/webui/test/test_action_form.js`。

`spotify.c` / `services.c` / `svc_task.c` / `svc_img.c` (NVS、`esp_http_client`、PSA、`esp_jpeg`、FreeRTOS) と Web UI のハンドラはホストでは実行できず、ファームウェアのビルド (`-Werror`) と実機で確認する。**実際の Spotify との通信は未検証** (開発環境から Spotify に到達できないため)。既知の割り切り: プレイリストモードの現在位置は再生中のコンテキストからは決めず先頭から始まる / 取得するプレイリストは先頭 50 件。
