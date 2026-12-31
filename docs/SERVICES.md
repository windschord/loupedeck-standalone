# サービスレジストリ (外部サービス連携の共通基盤)

Spotify のような「外部サービスをキー/ダイヤルから操作する」機能を、サービスごとに別のアクション型や UI を作らずに追加できるようにした共通基盤。`components/services` が次を提供し、各サービス (`components/spotify` など) は **const のテーブルとフック関数を登録するだけ**で済む。

* **レジストリ**: サービス ID・表示名・認証方式・操作 (op)・ダイヤルモードと、それぞれのパラメータのスキーマ。
* **汎用アクション** `{"type":"service","service":"<id>","op":"<op>", ...パラメータ}`。スキーマで検証する。
* **サービスダイヤル**: ノブに割り当てるモードのリスト。回すと現在のモードの操作になり、押すと選んだ候補に決まるか、次のモードに切り替わる。状態は実行時のみ (保存しない)。
* **スキーマ駆動の Web UI**: `GET /api/services` が返すスキーマから、アクション入力・ダイヤルエディタ・「連携」タブが自動生成される。**サービスを足しても UI のコードは変更不要。**
* **共通の認証モジュール**: OAuth2 PKCE (verifier / challenge / state、認可 URL、貼り付けた URL の解析、トークン交換・更新、refresh token のローテーション)。秘密は NVS にサービスごとの名前空間で保存し、どの API にも出さない。

## 構成

```
キー/ボタン ─ アクションワーカー ──┐
Berry (script タスク) ─ services_call ─┤→ svc->exec()  ─HTTPS→ サービスの API
ノブ ─ USB 受信 (ブロックしない) → 原子カウンタ → サービスタスク → 状態機械 → svc->dial_*() ─HTTPS→ …
                                                     └→ 側画面 (config オーバーレイ)
Web UI ─ GET /api/services, POST /api/services/<id>/… ─ 認証モジュール ─HTTPS→ 認証サーバー
```

| ファイル | 役割 |
|---|---|
| `components/services/include/svc_core.h`, `svc_core.c` | ESP-IDF に依存しない純粋なロジック: スキーマ型、レジストリ、パラメータ/アクション/ダイヤルの検証、`GET /api/services` 用の JSON 生成、ダイヤルの状態機械 (時刻を引数で渡す)、OAuth2 PKCE のヘルパ、UTF-8 の切り詰め。ホストテスト対象 |
| `components/services/include/services.h`, `services.c` | 登録、NVS、PSA (乱数/SHA-256)、`esp_http_client` (証明書バンドルで検証)、トークン更新と 401 の再試行 (`svc_api_call`)、`service` / `service_dial` アクション型 |
| `components/services/svc_task.c` | サービスタスク (ダイヤルの実行と側画面の描画) |
| `components/services/svc_img.c`, `svc_img_core.c`, `svc_img_card.c` | 画像ヘルパ (ジャケット): URL → HTTPS 取得 → JPEG デコード → キーに合わせて縮小 → PSRAM と SD カードのキャッシュ。純粋部分 (URL 検査、縮小率の選択、全体を収める箱型縮小、キャッシュのキーと LRU) は `svc_img_core.c`、SD カードのファイルの読み書きは `svc_img_card.c` で、どちらもホストテスト |

側画面 (60x90) の表示: 1 行目はモードの **シンボル** (`svc_mode_t.icon` = LVGL 内蔵シンボルの UTF-8、`SVC_SYM_*`。日本語の `label` は Web UI 用で側画面には出さない)、2 行目以降が値 (数値ありは数値とバー)。描画 (`components/render/render.c` の `draw_side_text`) は、本文を 1 行に収まる最大サイズ (20 → 14px) で出し、収まらなければ 14px で単語単位に折り返して末尾を `...` で省略する (単語の途中では折らない)。フォントに無い文字 (TTF 未アップロード時の日本語の曲名など) は `rt_sanitize` が取り除き、取り除いた結果が空の行は `~` になる (豆腐 □ を出さない)。ユーザー TTF があれば内蔵フォントへのフォールバックを含めて描画可能な文字だけが残る。キーのラベルも、1 語が幅を超える場合はフォントを小さくする (中 → 小)。
| `components/spotify/` | Spotify サービス (`spotify_core.c` が純粋部分、`spotify.c` がフック) |
| `components/webui/webui.c`, `www/index.html` | `/api/services*` とスキーマ駆動のフォーム |

初期化順序 (`main.c`): `actions_init()` → `script_init()` → `services_init()` → `spotify_init()` (= `services_register`) → `config_init()` → `services_start()` / `spotify_start()`。設定の検証が `service` / `service_dial` 型とスキーマを知っている必要があるため、登録は `config_init()` より前に行う。一方、起動時に設定を読むタスク (ダイヤルのタスク、画像の取得ワーカー、Spotify のワーカー) は設定のミューテックスが作られる `config_init()` の成功後に `services_start()` / `spotify_start()` で起動する (前に起動するとミューテックス未作成で落ちる)。`services_init()` に失敗してもほかの機能は動き、Web UI の `/api/services` は 503、ダイヤルは通常の cw/ccw/press アクションに戻る。

## スキーマ (`svc_core.h`)

```c
static const svc_param_t P_STEP[] = {
    { .name = "step", .label = "音量の刻み (%)", .type = SVC_P_INT, .min = 1, .max = 100, .def = 5 },
};
static const svc_op_t OPS[] = {
    { "volume_up", "音量を上げる", SVC_IN_ANY, P_STEP, 1 },
    ...
};
static const svc_mode_t MODES[] = {
    { "volume", "音量", SVC_MODE_DELTA, 500 /* flush_ms */, PM_VOLUME, 1, SVC_SYM_VOLUME_MAX, SVC_BROWSE_NONE },
    { "device", "デバイス", SVC_MODE_SELECT, SVC_DIAL_CANCEL_MS, NULL, 0, SVC_SYM_LIST, SVC_BROWSE_NONE },   /* 末尾 = icon (SVC_SYM_* または NULL)、組になるモード */
};
```

* **パラメータ型**: `SVC_P_INT` (min/max/def)、`SVC_P_STRING`、`SVC_P_ENUM` (`choices = "a|b|c"`、`choice_labels` で日本語表示)、`SVC_P_URI` (文字列 + `check` 関数で意味の検証、例: Spotify の URI/URL の正規化)、`SVC_P_URILIST` (文字列の配列、各要素を `check`)。`required` / `max_len` / `max_items` / `hint` (入力欄のプレースホルダ)。未知のキーは**拒否**する (綴り間違いを黙って無視しない)。`SVC_P_ENUM` の選択値は 63 バイトまで (describe がそのまま Web UI に渡し、Web UI が同じ値を送り返すため。超える定義は登録時に拒否)。`SVC_P_STRING` の値は前後の空白も含めて保持される (Web UI も trim しない)。
* **op の `inputs`**: そのオペレーションが向く入力 (`SVC_IN_KEY` = キー/ボタン、`SVC_IN_KNOB_ROTATE` = ノブの右/左回し、`SVC_IN_KNOB_PRESS`)。ファームウェアはどの入力にも割り当てを許すが、Web UI は向かない入力では「(この入力には不向き)」と表示する。
* op ID・モード ID・パラメータ名は `[a-z0-9_]`、op / モードの ID は 16 文字まで、**サービス ID は 11 文字まで** (NVS の名前空間 `svc_<id>` が 15 文字に収まるように。超えると登録時に拒否)。`_` で始まる op は内部用 (`_link`) で、ユーザーのアクションとしては受け付けない。
* 定義自体は登録時に `svc_def_check()` で検査される (ID の重複、範囲の矛盾、enum とラベルの個数、必要なフックの欠落など)。

## キーの表示 (`key_face`) と生成ページ (`vpage`)

サービスは、キーに配置されたそのサービスの op の**見た目**を決められる (任意のフック)。

* `key_face(svc, op, action, own, img, out)`: UI タスクがキーを描くとき、アクションが `{"type":"service",...}` ならサービスに尋ねる。`out` (`svc_face_t`) に **シンボル** (LVGL 内蔵、`SVC_SYM_*`)、**画像** (90x90 RGB565、`img` に書く)、**キャプション**、前景 / 背景色、再描画用の署名 `sig` を返す。`own` = そのキーに利用者が書いたもの (`SVC_OWN_LABEL` / `SVC_OWN_ICON`。0 = どちらも無い)。**キーに明示したラベル / アイコンは常に自動アイコンに勝つ** (サービスは `own` があれば画像・アイコンを返さないのが決まり。ジャケットだけは、ラベルがあっても返してよい)。`cover = true` の画像はジャケットとして扱い、切らず、何も重ねずに、キーの見える範囲へ縮めて出す。キャプションか、キーのラベルは、その下に出る (REQ-0053)。**ネットワークでブロックしてはいけない** (状態はキャッシュから読み、画像は `svc_image_get()` がキャッシュの有無だけ返してバックグラウンドで取得する)。
* `key_state(svc, op, text, cap)` (任意): オン・オフを切り替えるキー (`"toggle": true`) に出す状態。1 = オン、0 = オフ、-1 = 分からない。`text` には `On` / `Off` の代わりに出す ASCII の文字を書ける。UI タスクから呼ばれるので、`key_face` と同じくネットワークでブロックしてはいけない。
* `running(svc, op, on)` (任意): `exec(op)` を始める直前 (`on = true`、io ロックを待つ前) と、終わった時・始められなかった時 (`on = false`) に呼ばれる。サービスは、操作の結果になるはずの見た目をここで先に出し、失敗したら戻せる (REQ-0060)。ネットワークでブロックしてはいけない。
* `vpage` (`svc_vpage_t`): サービスが**生成するキーのページ** (Spotify の曲リスト)。`active()` の間は設定のキーの代わりに `key(idx, img, out)` が各キーを返し、タッチは `touch(idx)`、ノブの回転は `rotate(delta)` が先に受け取る (`true` で消費。設定済みのアクションは動かない)。設定のページ切り替え・設定の保存 (`CONFIG_EVT_PAGE_CHANGED` / `RELOADED`) で `close()` が呼ばれる。いずれもブロックしてはいけない (重い処理はサービス自身のワーカーに渡す)。**呼ばれるスレッドは同じではない**: `key()` は UI タスクの描画ループ (`redraw_all`)、`touch()` / `rotate()` / `close()` はイベントループ (USB・設定イベントのハンドラ)、`active()` はその両方から呼ばれる。したがってフックが共有する状態 (表示中のページ、押下の要求など) には自前の同期 (ミューテックス) が必要で、Spotify の曲リストは `s_cache_lock` で守っている。
* 画像ヘルパ `svc_image_get(url, out)`: メモリにあれば 90x90 の画像をコピーして `true`、なければ `false` を返して、裏での読み込みを 1 回だけ予約する (同じ URL を重複して並べない、失敗した URL は 1 分休む)。予約は、まず SD カードを読むタスク (`svc_img_card`) が受け、カードに無い時だけ取得するタスク (`svc_img`) に渡す。カードにある画像が、ほかの画像の取得を待たないようにするため。取得は `svc_http_get_limited()` (最大 256 KB、トークン無し、15 秒) で、画像は API とは別のサーバーから届くので、サービスの io ロックは取らない (API の操作と互いに待たせない)。取得した画像は、待っている画像が無くなってからカードに書く ([SPOTIFY.md](SPOTIFY.md) の「ジャケット画像の取り込み」)。連携の相手が変わった時は、サービスが `svc_image_forget()` で全部捨てる。届いたら `config_request_redraw()` で再描画を要求する。デコードは managed component `espressif/esp_jpeg` (tjpgd、ベースライン JPEG)。
* `services_dial_redraw()`: サービスの状態が変わったとき、表示中のページのダイヤルの側画面を描き直させる (ポーリングで曲が変わった時など)。

メイン (`main.c`) の描画ループは、キーごとに `vpage` → `key_face` の順に尋ね、返れば `render_key_face()` (背景 + 画像 + 大きいシンボル + 下部のキャプション帯)、無ければ従来の `render_key()` で描く。署名 (`render_key_face_sig`) が同じキーは再描画も USB 転送もしない。

## ダイヤルモード

ノブの設定に `dial` を書く (ノブ 1〜6 のみ)。

```json
{ "index": 5,
  "dial": { "type": "service_dial", "service": "spotify",
            "modes": [ {"mode":"track"}, {"mode":"playlist"}, {"mode":"device"},
                       {"mode":"volume","step":2}, {"mode":"seek","seconds":10} ] } }
```

* `modes` は 1〜8 個、**並び順がモードの切り替え順** (同じモードは 2 回書けない)。各要素の `mode` 以外のキーはそのモードのパラメータ (スキーマで検証)。
* `service_dial` は `knobs[].dial` にだけ書ける。キーの `action` やノブの `cw` / `ccw` / `press`、ボタンの `action` に書くと設定の検証で拒否される (実行できないアクションを受理しない)。
* `dial` があるノブでは、**回す = 現在のモードの操作**。押し込みは次の順に決まる。Berry の `on_knob` / `on_knob_press` は従来どおり呼ばれる。
  1. 選んでいる候補がある: **その候補に決める** (モードは変わらない)。
  2. モードが 2 つ以上: **次のモード**へ切り替える。
  3. モードが 1 つだけ: そのノブの `press` のアクションを実行する (REQ-0049)。`press` が無ければ、今の状態や一覧を取得し直す。通信待ちで 2 秒以上遅れた押し込みは捨てる (アクションも取得し直しも行わない。受け付けた後の、アクションワーカーの順番待ちは数えない。照明などが、押してからだいぶ後に切り替わらないようにするため)。
  * 候補に決める時を除き、押してから処理するまでに設定が保存された押し込みは捨てる (押した時とは別のアクションやモードにならないように)。
* `dial` があるノブの `cw` / `ccw` は使われない。`press` も、モードが 2 つ以上のときは使われない。
* モードの状態 (今どのモードか、選択中の候補) は**実行時のみ**で、ページ × ノブごとに持つ。再起動でリセット (先頭のモード)。設定を保存し直しても、そのノブの `dial` が変わっていなければ現在のモードは保たれる。

### モードの種類と状態機械 (`svc_dial_*`)

| 種類 | 回したとき | 例 |
|---|---|---|
| `SVC_MODE_DELTA` | 目盛りを足し合わせ、`flush_ms` ごとに**正味の値 1 回**だけ `dial_step(net)` を呼ぶ。最初の 1 目盛りはすぐ送る (反応の良さ)、続く目盛りは次の送信まで溜める。0 なら毎イベント | 音量 (250ms)、シーク、曲送り |
| `SVC_MODE_SELECT` | 手元で候補を動かすだけ (一覧の端は輪になる)。回している間は何も変えず、通信もしない。**押した時に** `dial_apply(index)` で確定する。最後の操作から `flush_ms` (`SVC_DIAL_CANCEL_MS` = 5 秒) たつと候補を取り消す (REQ-0046) | プレイリスト、デバイス |

* **決める**: 候補がある時の押し込みは、表示している候補に決めるだけで、モードは変えない。候補が無い時の押し込みは、溜まっている DELTA の目盛りを送ってから次のモードへ移る。
* **決めるのに失敗した時** (通信の失敗など): 候補は残るので、もう一度押すと、同じ候補でやり直せる (`ERR` の間に一覧が読み直されて並びが変わっても、別の候補にはならない)。5 秒は失敗が分かった時から数え直す。やめる時は、5 秒さわらずに待つと取り消される。候補が一覧から消えていた時 (`SVC_DIAL_GONE`) は候補を取り消す。
* **決める間の押し込み**: 決めるための通信が終わる前に、続けて押した分は捨てる (始まったばかりの曲を止めたり、モードを変えたりしないため)。その間に回した分は残す。
* **見えていない候補は決まらない**: 通信待ちの後ろに並んだ入力では、押した時にまだ画面に出ていなかった候補ができることがある。その押し込みと、`Loading` の間の押し込みは捨てる (`svc_dial_press_blind()`)。逆に、押した時に出ていた候補が、処理するまでに取り消された時も捨てる (候補を選んだつもりの押し込みで、別の操作が動かないように)。
* **一覧を選ぶたびに読む** (`dial_prepare`、省略可): 候補が無い状態から回した時に、`run = false` で「読む必要があるか」を尋ね、あれば側画面に `Loading` を出してから `run = true` で読む。候補がある間は読み直さない (見ている一覧が入れ替わらないように)。読んだ後にもう一度 `run = false` で尋ね、まだ必要なら読めなかったとして扱う。読めなかった時は、終わってから 3 秒あけてやり直す。
* **組になるモード** (`browse`): `SVC_BROWSE_PARENT` (プレイリスト) の候補が、`SVC_BROWSE_CHILD` (その中の曲) の一覧を決める。同じページ・同じサービスのノブどうしで、子を回すと親の候補の 5 秒も数え直し、親を回すと子の候補を取り消し、どちらかを決めると両方の選択を終える (`svc_dial_relation()`)。子を決めるのに失敗した時も、親の 5 秒を数え直す。ノブの位置には関係しない。
* 今の項目が分からない時の最初の 1 目盛りは、右なら先頭、左なら末尾の項目を出す。
* 候補がある間は、押すと決まる印を側画面に出す。1 行目が ▶ になり、ジャケットか内蔵アイコンがある時は、1 行目の代わりに、いちばん下に `Press` の帯が出る。
* 一覧が空のとき (起動直後でネットワーク未接続など) は、回すと `dial_enter()` を再実行して一覧を取得し直す (前回の enter から 3 秒以上あけて)。それまでは何も起きない。
* 状態機械は時刻を引数で受け取る純粋な関数で、ホストテストで検証している (`svc_dial_rotate/press/tick/wait_ms`)。

### 側画面 (ダイヤル横の 60x90)

サービスタスクが `dial_view()` の結果をオーバーレイ (`config_overlay_knob_show()`) として側画面に出す (ページごと、実行時のみ)。1 行目がモード名、続けて値:

* `has_value` なら数字 + バー (音量など)。モード名 1 行 + 数字。
* それ以外はモード名の下にテキスト (曲名、プレイリスト名、デバイス名、シーク位置など)。**全角 18 文字**で切って `…` を付ける (60px 幅の枠に折り返して収まる量)。
* 絵がある項目 (`svc_view_t` の `art` と `art_url`): 上に 44x44 の絵、下に名前を出す (候補の間は 1 行と、いちばん下に `Press` の帯。候補でない間は 2 行まで)。絵と文字は、本体の縁に隠れない範囲に置く (REQ-0053)。絵の上には何も重ねず、角を丸める (半径 4px)。届くまでは灰色の四角に ♪ を出す。ノブの 1 行目 (モードの印) と内蔵アイコンは、絵の代わりに省く (絵が無い項目では、内蔵アイコンを出す)。ノブに SD カードの絵を設定している時と、PC から表示を上書きしている時は、そちらが勝つ。描く時に UI タスクが `services_side_face()` で受け取る。
* 選んでいる候補の絵は、ほかの絵より先に扱う (`svc_image_get_choosing()`)。カードにあればすぐ読み、無ければノブが 0.15 秒止まってから取得する。回している途中で始めると、止まった所の絵がその取得を待つため。通り過ぎた候補の絵は、取得が始まっていなければ捨てる (ノブごと。決めた時と取り消した時も)。
* モードが 2 つ以上のダイヤルは、候補が無い時、名前の前にモードの印を付ける。
* 選択型で候補を動かしている間は候補の名前、確定前であることが分かる。
* 通信に失敗すると 3 秒間 ⚠ と `ERR` が出てから元の表示に戻る (理由は連携タブの「直近のエラー」とログ)。
* 表示の色・背景・バーの形は、そのノブの設定 (`label_color` / `bg` / `bar` など) に従う。`label` は dial が使うので設定しても上書きされる。

## 認証モジュール

`auth` が `SVC_AUTH_OAUTH_PKCE` のサービスは `svc_oauth_t` (`authorize_url`、`token_url`、`redirect_uri`、`scopes`) を渡すだけで、次を共通モジュールが行う。

1. **Client ID** の保存 (`POST /api/services/<id>/client`)。変更するとその Client ID に紐づく連携は解除される。保存は「refresh token の NVS レコードを先に消す → Client ID を書く」の順で (どちらも状態ロックを持ったまま)、どこで失敗・停電しても、古い Client ID 向けのレコードが残ったまま Client ID だけ変わることはない (後で元の ID に戻しても古い連携は復活しない。途中で止まった場合は連携が外れるだけ)。再認可の成功 (`store_tokens` の初回リンク) も連携の世代を進める。
2. **認可の開始** (`.../auth/start`): `code_verifier` (乱数 64 バイトの base64url) / `state` を RAM に作り、`code_challenge = BASE64URL(SHA256(verifier))` 付きの認可 URL を返す。30 分で失効。
3. **貼り付けて完了** (`.../auth/finish`): ブラウザが開けないリダイレクト先 (Spotify は `http://127.0.0.1:8888/callback`) の**URL 全体 (または `?code=…`、コードだけ)** を貼る。`state` を照合し (URL / クエリの形で貼った場合は `state` 必須、コード単体のみ照合なしで可: PKCE が結び付ける)、トークン交換は**アクションワーカー**で行う (httpd タスクで HTTPS しない)。
4. **更新**: access token は期限の 60 秒前に refresh token で更新。応答に新しい refresh token があれば NVS を更新 (**ローテーション対応**)。API が 401 を返したら 1 回だけ更新して再試行 (`svc_api_call`)。
5. **解除** (`.../unlink`): refresh token を消す。

| 項目 | 保存先 | API への出力 |
|---|---|---|
| refresh token | **NVS** 名前空間 `svc_<id>`、キー `refresh` | しない |
| Client ID | NVS (同名前空間、`client_id`) | 返す (秘密ではない) |
| access token / verifier / state | RAM のみ | しない |

* `config.json` に秘密は入らない。SD カードは抜けて他の機器で読めるので、秘密は内蔵フラッシュの NVS に置く (全消去でも消えない。消すのは「連携を解除」)。NVS は暗号化していない。
* API はすべて認証が必要で、変更系は CSRF の検査も受ける (`AUTH_GUARD`、[AUTH.md](AUTH.md))。

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/api/services` | `[ {id, name, auth, setup_help, redirect_uri?, ops:[{id,label,inputs:["key","rotate","press"],params:[…]}], modes:[{id,label,kind:"delta"|"select",params:[…]}], status:{linked, unlink_pending, not_saved, client_id_set, client_id, auth_pending, last_error}} ]`。パラメータは `{name,label,type,required,min/max/default | choices | max_len,max_items,hint}`。`unlink_pending`: 解除を NVS に保存できておらず、再起動すると連携が戻る。`not_saved`: 新しい refresh token を NVS に保存できておらず、再起動すると連携が切れることがある (連携を使うたびに保存し直す)。どちらも「連携」タブに出す。**トークン類は含まない** |
| POST | `/api/services/<id>/client` | `{"client_id":"…"}` |
| POST | `/api/services/<id>/auth/start` | `{"url":"…"}` |
| POST | `/api/services/<id>/auth/finish` | `{"input":"…"}` (最大 14 秒待つ。タイムアウトは 504。504 を返した時点でその認可 (同じ世代・試行番号のもの。より新しい認可や保存済みの連携は消さない) は破棄され、遅れて終わったトークン交換の結果は保存されない。ワーカーはキューから取り出した時点で期限を確認し、io ロック待ちとトークン交換 (`http_do`) には同じ絶対期限の残り時間だけを使う (新しい 15 秒を与えない)。逆に保存が始まっていれば 504 ではなく実際の結果 (成功) を返す) |
| POST | `/api/services/<id>/unlink` | 連携解除 |

認証情報 (OAuth サービスの Client ID と refresh token) のバックアップ用の C API が `services.h` にある (HTTP 経路は `POST /api/backup/secrets[/import]`、[`docs/BACKUP.md`](BACKUP.md)): `services_export_secrets()` は状態ロックだけを取って現在の値を読む (ネットワークなし)。`services_import_secrets()` は `services_set_client_id()` と同じ順序 (refresh レコードを先に消す → Client ID → 新しいトークンを新 Client ID に結び付けて保存) を 1 回の状態ロックの中で行い、`forget_link_locked()` で世代を進める。つまり古い連携のアクセストークン・保留中の認可・遅れて返るトークン更新の結果は破棄され、復元したトークンは次の呼び出しから使われる。入力は `svc_secrets_check()` (`svc_core.c`、ホストテスト) で検査する。

## スレッドとロック

* **USB の受信コールバック (イベントループ) はブロックしない**: ノブの回転/押し込みは `services_dial_rotate/press()` が原子カウンタに足してサービスタスクを起こすだけ (目盛りは失われない)。
* **ネットワークはワーカー/専用タスクで**: `service` アクションはアクションワーカー (12KB スタック)、ダイヤルは専用のサービスタスク (`svc_dial`, 12KB)、Berry の Spotify 呼び出しは専用ヘルパータスク (`script_spotify`, 14KB) で実行し、script タスクは全体 15 秒の期限で待つ (超過時はエラーを返し、ヘルパーは自力で終わる)。**httpd タスクは HTTPS をしない** (トークン交換はワーカーに投げて待つ)。
* サービスごとに **io ロック** (1 度に 1 リクエスト。待ち時間はアクション 20 秒、ダイヤルの step/apply 15 秒、ダイヤルの enter / prepare 3 秒、スクリプト 10 秒) と、短い **状態ロック** (Client ID・トークン・最後のエラー。ネットワーク I/O 中は持たない (NVS 書き込みの数 ms だけ持つ) ので Web UI の状態取得が詰まらない)。`exec` / `dial_enter` / `dial_step` / `dial_apply` / `dial_prepare` (`run = true`) は io ロックを持った状態で呼ばれる。`dial_view` / `dial_count` / `dial_current` / `dial_prepare` (`run = false`) は持たずに呼ばれるので、サービス側のキャッシュは別の小さいロックで守る。
* ダイヤルの連続操作はアクションワーカーのキュー (16 件) を使わずに、サービスタスク内の状態機械でまとめる (音量なら 0.5 秒に 1 回)。
* **入力の順序**: イベントループ側は入力 (ページ・ノブ・回転 / 押し込み) を 64 件の小さなキューに順に積み、サービスタスクが到着順に処理する。回転の合算は「同じページ・同じノブで、間に押し込みを挟まない直前の回転」とだけ行う。したがって「押してモードを切り替えてから回す」が逆順にならず、通信待ちの間に何度押してもそれぞれ 1 回ずつ処理され (上限による取りこぼしなし。例外は、[状態機械](#モードの種類と状態機械-svc_dial_)の「決める間の押し込み」と、モードが 1 つだけのノブで 2 秒以上遅れた押し込み)、入力は発生したページのダイヤルに届く。
* **時刻は 64 ビット** (単調時計のミリ秒)。32 ビットだと 49 日で巻き戻り、長時間触っていないダイヤルの `due()` 判定が壊れるため、タスクから状態機械 (`svc_dial_*`) まで `uint64_t` で渡す。
* **設定の入れ替え**: 設定が置き換わるたびに、全ページのバインドを検証し、削除・変更されたダイヤルのバインド (と保留中の候補) は破棄する。変更のないダイヤルは現在のモードを保つ。
* **一覧の候補の同一性**: SELECT モードの共有一覧 (プレイリスト / デバイス) は、候補として表示した時点の URI / デバイス ID を覚え、確定時にその ID で現在の一覧から探し直す (一覧が入れ替わっても別の項目を操作しない)。見つからなければ「選択した候補を特定できません。もう一度選んでください」とエラーにして、何も操作しない。
* **Berry の再読み込み**: `config_overlay_clear()` は `CONFIG_EVT_OVERLAY_CLEARED` を送り、サービスタスクがダイヤルの側画面を描き直す (通常の `CONFIG_EVT_OVERLAY_CHANGED` ではダイヤル自身の描画通知でも再描画が走るため区別している)。
* **スクリプトの期限**: `spotify.cmd()` / `spotify.now_playing()` は絶対期限 (15 秒) を持ち、`services_call_until()` が io ロック待ちと各リクエストにその期限を適用する。期限後に新しいリクエストは始めない。すでに送った要求の結果は「不明」として扱い、期限後に完了した結果は成功として返さない。
* **HTTPS 要求の時間は厳密に有限**: `esp_http_client_open/fetch_headers/read` は内部で recv を繰り返し、1 回の呼び出しが期限を超えうるため、`svc_http` は使い捨てのヘルパータスク (`svc_http`, 12KB) で要求を実行し、呼び出し側 (io ロックを持つ) は期限で待つのをやめる (Berry の `net.http` と同じ方式。ヘルパーは小さな読み取り単位 (64 バイト) ごとに中止フラグと残り時間を見て自分で終わり、接続を閉じて領域を解放する。同時に存在するヘルパーは 4 つまで (API と画像、それぞれの時間切れの後始末)、超えると即エラー)。**接続は、終わっても閉じずに同じホストの次の要求で使う** (`s_keep`、4 本まで。40 秒使わなければ使わず、次の要求の時に閉じる)。接続 (DNS・TCP・TLS) は小さな応答そのものより何倍も時間がかかるため。相手が先に閉じていた時は、新しい接続で 1 回だけやり直す。やり直すのは、2 回届いても結果が同じ GET と PUT だけ。POST (次の曲など) は 2 回実行されると困るので、10 秒以内に使った接続だけを使い、それでも切れていた時はやり直さずに失敗とする。トークンの要求 (認証の無い POST) は、毎回新しく接続する。1 回の `svc_api_call` (トークン更新 + API 呼び出し + 401 後の再試行) は**全体で 15 秒** (`HTTP_TOTAL_MS`) の期限を共有するので、io ロックの保持は最大 15 秒 + スケジューリング誤差。`exec` がその呼び出しを k 回行えば最大 k × 15 秒。
* エラーメッセージは日本語。`last_error` (連携タブとログ用の共有スロット) は状態表示専用で、呼び出し元への理由には使わない。呼び出しごとの理由は io ロックを取った時にリセットされる呼び出し用バッファ (`svc_op_error`) から、ロックを持ったまま読む。io ロックの取得に失敗した呼び出しは共有スロットに書かず、自分のバッファに固定文言を入れる (他の呼び出しの理由を上書き・取り違えしない)。
* **連携の完了 (`auth/finish`)**: 試行ごとの ID と状態 (待機中 / 完了 / 破棄) を専用ミューテックスで守る。ワーカーは「期限内かつ待たれている」ことを確認して NVS に保存し、結果を記録するまでをそのミューテックスの中で行う (保存は数十 ms)。待つ側はタイムアウト時に同じミューテックスを取り、ワーカーが保存を始めていなければ試行を破棄 (以後ワーカーは保存を拒否)、始めていれば実際の結果を返す。「504 を返したのに連携が成立する」ことはない。

## 新しいサービスの追加手順

1. `components/<name>/` を作り、`REQUIRES services` (`idf_component_register`)、`ld_strict_warnings()` を付ける。
2. **純粋ロジック** (パラメータの検証、応答の JSON パース等) を `<name>_core.c` に書き、ホストテストを足す (`components/spotify/test` が雛形)。
3. **テーブル**: `svc_param_t` / `svc_op_t` / (ダイヤルを提供するなら) `svc_mode_t`、認証が OAuth なら `svc_oauth_t`。
4. **フック**: `exec(svc, op, params)` (io ロック付きで呼ばれる。成功は 0、失敗は `esp_err_t`。ユーザー向けの理由は `svc_set_error()`、API 呼び出しは `svc_api_call()`)。ダイヤルを出すなら `dial_enter / dial_step / dial_count / dial_current / dial_apply / dial_view` (必要なら `dial_prepare`)。
5. **登録**: `svc_service_t` を const で定義して `services_register()`。`main.c` で `services_init()` の後に自分の `<name>_init()` を呼ぶ。
6. `main/CMakeLists.txt` の `REQUIRES` と、CI の警告 grep (`.github/workflows/build.yml`) に `<name>` を足す。
7. ホストテストを `scripts/host_tests_hardening.sh` / `scripts/host_coverage.sh` に足す。

**Web UI は変更不要** (スキーマから、アクションの「サービス」種類・ダイヤルエディタ・連携タブが出る)。OAuth のサービスは `svc_oauth_t` を渡すだけで連携タブにカードが出る。

## テスト

`components/services/test/run_host_test.sh` (ASan/UBSan、`-Wall -Wextra -Werror`): レジストリ (登録・重複・満杯・定義の検査)、パラメータ/アクション/ダイヤルの検証表、`GET /api/services` 用 JSON、ダイヤル状態機械 (合成・候補の取り消し・押し込み確定・32bit 時刻の折り返し)、ダイヤルの入力の順番待ち、UTF-8 切り詰め、OAuth ヘルパ (RFC 7636 のテストベクタ、URL/フォーム、貼り付け URL の解析)。`components/webui/test/test_action_form.js` はフォームのスキーマ駆動部 (サービスアクション / ダイヤルの往復変換と検証)。詳細は [`TESTING.md`](TESTING.md)。
