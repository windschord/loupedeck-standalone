# loupedeck-standalone

> 非公式プロジェクト。Loupedeck は Logitech の商標です。

Loupedeck Live (USB) を **ESP32-P4** に接続し、ネットワーク越しに使える**完全スタンドアロン**のデバイスにする ESP-IDF (v6.0+) ファームウェア。
PC もデスクトップソフトも不要。キー/ノブ/ボタンの操作を HTTP / MQTT / Wake-on-LAN 等のアクションに変換し、設定は Web UI で編集する。

```
Loupedeck Live --USB(CDC-ACM)--> ESP32-P4 --Ethernet--> LAN (HTTP / MQTT / WoL)
                                    ^
                              Web UI (http://loupedeck-standalone.local/)
```

## ハードウェア

* ボード: Waveshare **ESP32-P4-ETH** (内蔵EMAC + IP101 PHY, 16MB flash, PSRAM) を想定
* Loupedeck Live を USB-A ホストポートに接続
* **重要: USB-A ポートの VBUS に 5V が供給されること。** ボードによっては USB 5V 出力が電源経路/ジャンパ/スイッチ経由になっている。回路図で確認すること (TODO: 未確認)。電源は Ethernet PoE でなく USB-C 等から十分な電流 (Loupedeck + ボードで 1A 目安) を確保する。
* USB ホストが P4 の High-Speed / Full-Speed どちらの OTG に結線されているか未確認 (VERIFY)。Loupedeck Live は FS デバイスのはず。
* Ethernet のピン (Kconfig `Loupedeck-Standalone Ethernet`、`idf.py menuconfig`):

  | 項目 | 既定値 |
  |---|---|
  | MDC / MDIO | GPIO31 / GPIO52 |
  | PHY RST | GPIO51 |
  | PHY アドレス | 自動検出 (-1) |
  | RMII REF_CLK | GPIO50 (PHY が出力、P4 は入力 = `EMAC_CLK_EXT_IN`) |
  | TX_EN / TXD0 / TXD1 | GPIO49 / GPIO34 / GPIO35 |
  | CRS_DV / RXD0 / RXD1 | GPIO28 / GPIO29 / GPIO30 |

  同じ Waveshare ESP32-P4-ETH 上で動作実績のある兄弟プロジェクト (quad-ipkvm) の値と一致させている (回路図との照合は未実施)。リンクが上がらない場合はまずここを疑う。
* チップリビジョン: ESP32-P4 rev v3.x のみ対応 (rev v1.x は非対応、2026-12-18 決定)。実機の Waveshare ESP32-P4-ETH は rev v3.2。ESP-IDF 6.0.1 の既定の最小リビジョン (`CONFIG_ESP32P4_REV_MIN_301`) をそのまま使い、`CONFIG_ESP32P4_SELECTS_REV_LESS_V3` / `REV_MIN_100` は設定しない。
* `CONFIG_LDP_TEST_DEFAULTS` (テスト用ブランチのみ `sdkconfig.defaults` で有効): 初期値に実機確認用のデータを入れる。キー12個 (K0〜K11、ノブとは連動しない) とノブ6個、下部ボタン8個のテスト用 config.json と、`/data/scripts/main.be` が無いときに書き込まれるテストスクリプト (既存の `main.be` がこのテストスクリプトの旧版、つまり先頭のヘッダコメント行が同じで内容が異なる場合は、起動時に最新版へ上書きする。ヘッダが違うユーザー自身のスクリプトには触れない)。
  * キーに触れると緑になり、タッチ回数を表示する。
  * ノブは回すと値を一番近いキーに表示し、押すと 0 に戻る。
  * 下部ボタンは押すと LED の色が変わり、短く振動する。
  * すべてのイベントはスクリプトログ (`GET /api/scripts/log`) に出力される。
  * 既に config.json / main.be がある場合は効かない。ストレージ初期化 (`POST /api/storage/format`) の後にのみ適用される。

## ビルド / 書き込み

```sh
git clone --recurse-submodules <repo>   # Berry は git submodule (既存クローンは: git submodule update --init --recursive)
. $IDF_PATH/export.sh          # ESP-IDF v6.0.1 以上
idf.py set-target esp32p4
idf.py build                   # 初回は managed components をレジストリから取得
idf.py -p /dev/ttyUSBx flash monitor
```

managed components (`idf_component.yml`): `espressif/usb_host_cdc_acm`, `joltwallet/littlefs`, `espressif/mdns`, `lvgl/lvgl` (^9.2, 9.2.2 でビルド確認)。
パーティション (16MB): nvs / phy_init / factory 3MB / littlefs 4MB (`partitions.csv`)。残りの約9MBは OTA 用に空けてある。

起動後、DHCP で IP を取得し、`http://loupedeck-standalone.local/` (mDNS) で Web UI にアクセスできる。

> **ホスト名について**: mDNS / DHCP のホスト名は `idf.py menuconfig` → `Loupedeck-Standalone Ethernet` → `LDP_HOSTNAME` (既定 `loupedeck-standalone`) で決まる。カスタムのホスト名を使う場合や、古い `sdkconfig` (旧名称 `loupedeck-p4` など) を引き継いでビルドする場合は、**ビルド・書き込みの前に** `LDP_HOSTNAME` を確認/変更すること。`sdkconfig` に保存済みの値が優先されるため、既定値を変えても反映されず、上記 URL で接続できないことがある (その場合は `idf.py menuconfig` で直すか `sdkconfig` を削除して `idf.py set-target esp32p4` からやり直す)。

> **既存の `sdkconfig` について**: `sdkconfig.defaults` の値は、すでに `sdkconfig` に保存されている設定を上書きしない (ESP-IDF の仕様)。ESP-IDF や `sdkconfig.defaults` を更新した後に古い `sdkconfig` を使い回すと、新しい既定値が反映されないことがある。既存の `sdkconfig` があるチェックアウトでは、**ビルドの前に** `sdkconfig` を削除してから `idf.py set-target esp32p4` を実行すること (`LDP_HOSTNAME` などの手元の設定は `idf.py menuconfig` で入れ直す)。

## 構成

| ディレクトリ | 役割 |
|---|---|
| `main/` | `app_main`: NVS, event loop, 各コンポーネント初期化、イベント配線、UIタスク |
| `components/loupedeck/` | USBホスト + CDC-ACM、ハンドシェイク、0x82フレーミング、RX再構成、API、イベント |
| `components/netif_eth/` | 内蔵EMAC + IP101、DHCP、mDNS (`loupedeck-standalone`) |
| `components/config/` | LittleFS (`/data`)、`config.json`、検証、原子的保存、アイコン保管 |
| `components/actions/` | アクションレジストリ (`http`, `mqtt`, `wol`, `page`) とワーカータスク |
| `components/services/` | 外部サービス連携の共通基盤: サービスレジストリ、`service` アクション、ノブの**ダイヤルモード**、共通の OAuth2 PKCE (トークンは NVS)、`/api/services`。詳細は [`docs/SERVICES.md`](docs/SERVICES.md) |
| `components/spotify/` | Spotify サービス (再生操作、プレイリスト/デバイス/音量/シークのダイヤル、再生中のジャケット・アイコン表示のキー・曲リストのページ)。詳細は [`docs/SPOTIFY.md`](docs/SPOTIFY.md) |
| `components/backup/` | 設定のバックアップ/復元のうち本体側で行う部分: 連携情報 (Client ID・refresh token) の暗号化 (PBKDF2-HMAC-SHA256 + AES-256-GCM、PSA Crypto) と封筒の解析。詳細は [`docs/BACKUP.md`](docs/BACKUP.md) |
| `components/berry/` | Berry 言語 (git submodule, upstream master `9f6fbc9`) のラッパー。`berry_conf.h` とビルド時の定数テーブル生成 |
| `components/script/` | スクリプト実行: 専用タスク、`ld`/`net`/`spotify` モジュール、`script` アクション、スクリプト保存 |
| `components/render/` | 90x90 RGB565 キー画像・60x90 のダイヤル横画面の合成 (背景色 + アイコン + LVGL v9 によるラベル/値バー) |
| `components/webui/` | REST API と埋め込み Web エディタ |
| `docs/PROTOCOL.md` | プロトコルの調査結果 (上流 foxxyz/loupedeck の行番号つき) |
| `docs/SERVICES.md` | サービスレジストリ、ダイヤルモード、認証モジュール、サービスの追加手順 |
| `docs/SPOTIFY.md` | Spotify 操作の設計・セットアップ・設定例・トラブルシューティング |

スレッド方針: USB の受信コールバックは**ブロックしない** (イベントを `esp_event_post(..., 0)` するだけ)。アクションは専用ワーカータスク、描画は UI タスクで実行する。

## 設定 (`/data/config.json`)

```json
{
  "brightness": 6,
  "haptic": { "enabled": true, "strength": "short" },
  "active_page": 0,
  "mqtt": { "uri": "mqtt://192.168.1.10:1883" },
  "pages": [{
    "name": "Home",
    "keys": [
      { "index": 0, "bg": "#0050A0", "icon": "lamp.rgb565", "label": "Lamp",
        "label_color": "#FFFFFF", "label_size": "medium", "label_pos": "bottom",
        "action": { "type": "mqtt", "topic": "home/lamp", "payload": "toggle", "qos": 0, "retain": false } }
    ],
    "knobs": [
      { "index": 2, "cw":  { "type": "http", "method": "POST", "url": "http://host/vol/up" },
                    "ccw": { "type": "http", "method": "POST", "url": "http://host/vol/down" },
                    "press": { "type": "page", "delta": 1 },
                    "label": "Vol", "bg": "#102030", "label_color": "#FFFFFF", "bar": "horizontal" },
      { "index": 4, "label": "Bass", "icon": "bass.rgb565", "label_size": "small", "label_pos": "bottom" }
    ],
    "button_color": "#00A0FF"
  }]
}
```

* `haptic`: 押したときの振動 (省略可。**既定はオン**: `haptic` キー自体が無い場合や `enabled` を省略した場合もオン、`enabled: false` を明示したときだけオフ)。オンのとき、キーのタップ (タッチ開始)・ノブの押し込み・下のボタンを**押した瞬間**に振動する (離したとき・ノブの回転では鳴らない。キー外のタッチも対象外)。`strength` は `short`/`medium`/`long` (= `ld.vibrate` のパターン 1/10/15、既定 `short`)。保存後、次の操作からすぐ反映される。Web UI の「押したときの振動」チェックボックスと「強さ」で設定できる。
* `brightness`: 0..10。`active_page` は起動時のページ (ページ切替は実行時のみでフラッシュには書かない)。
* キー `index`: 0..11 (Live、行優先 4x3)。キーは**タップ(タッチ開始)**で `action` を実行。
* キーのラベル (`label`, UTF-8 で 47 バイトまで): `label_color` (`#RRGGBB`, 既定 `#FFFFFF`)、`label_size` (`small`/`medium`/`large` = Montserrat 14/20/28 px, 既定 `medium`)、`label_pos` (`top`/`center`/`bottom`, 既定 `center`)。長いラベルは 86px 幅で折り返す。アイコンがある場合は文字の背後に半透明の黒を敷く。
* ノブ `index` はハードウェアID: 1=TL, 2=CL, 3=BL, 4=TR, 5=CR, 6=BR。`cw`/`ccw` は回転、`press` は押し込み。
  * `repeat` (省略可): `"step"` (既定) = 1 回の回転イベントが複数コマ (`|delta|` > 1) のとき `cw`/`ccw` を**コマ数だけ繰り返し実行**する / `"once"` = イベントごとに 1 回だけ実行する。暴走防止のため 1 イベントあたり最大 10 回。`press` には影響しない。Berry の `on_knob(id, delta)` には常に実際の `delta` が渡る。
* `dial` (省略可、ノブ 1〜6): サービスの**ダイヤルモード**。`{"type":"service_dial","service":"spotify","modes":[{"mode":"volume","step":2},{"mode":"track"},{"mode":"playlist"}]}`。**押し込み = 次のモード、回す = 現在のモードの操作**になり (モードは実行時のみ保持)、そのノブの `cw`/`ccw`/`press` は使われない。側画面にモード名と値が出る。詳細は [`docs/SERVICES.md`](docs/SERVICES.md)。
* **Web UI のダイヤル編集**: キーのグリッドの左右に、実機と同じ並びで細い枠 (60x90) が 3 つずつ出る (左: TL/CL/BL = 1〜3、右: TR/CR/BR = 4〜6)。枠には設定したラベル・背景色・アイコンが表示され、クリックで選択 (黄枠) すると右のパネルがダイヤル編集に切り替わる。ダイヤル横の画面の項目 (ラベル/文字色/サイズ/位置/背景色/アイコン (60x90, 画像から変換してアップロード可)/バー)、回転の実行回数 (`repeat`)、`cw` (右回し)・`ccw` (左回し)・`press` (押し込み) の action JSON を編集でき、各 action は「テスト実行」(`POST /api/actions/test`) で試せる。「ダイヤルに反映」で設定に入れ、「ダイヤル削除」でそのエントリを消す。どちらも「保存」を押すまでフラッシュには書かれない。Live S (横画面なし) では表示の項目を隠し、アクションだけ編集できる (`GET /api/state` の `loupedeck.side_screens` で判定。未接続のときは表示の項目も出す)。
* **Web UI のアクション入力フォーム** (キーの action、ダイヤルの `cw` / `ccw` / `press` で共通): 「種類」(なし / http / mqtt / wol / page / script / サービス) を選ぶと種類ごとの入力欄が出る。
  * `http`: method (GET/POST/PUT/PATCH/DELETE/HEAD)、URL (`http://` か `https://`)、body、headers (名前/値の行を追加・削除)、`timeout_ms` (最大 10000)。
  * `mqtt`: topic (必須)、payload、qos (0〜2)、retain。 `wol`: MAC アドレス (`aa:bb:cc:dd:ee:ff`)、broadcast (省略可、IPv4)。
  * `page`: 「ページを指定」(既存ページから選択) か「前後に移動」(+1 / -1)。 `script`: `fn` (関数名)、`args` (最大 8 個。文字列 / 数値 / 真偽 / null / JSON)。
  * 「詳細 (JSON)」にチェックすると生の JSON を直接編集できる。フォームと JSON は相互に変換され、フォームに無いキー (将来の項目など) は消えずに保持される。JSON が不正、またはフォームで扱えない形式 (未知の `type` など) のときはエラーを出して JSON 表示のままになる。
  * 入力はファームウェアの検証と同じ規則で画面上でも検査する (必須項目・範囲・MAC 形式・URL スキーム)。最終的な判定は本体側で、保存時のエラーは従来どおり表示される。各「テスト実行」ボタンは組み立てた action をそのまま `POST /api/actions/test` に送る。
  * フォームの変換関数は `www/index.html` 内の純粋関数で、`components/webui/test/test_action_form.js` (Node) でテストできる (`scripts/host_tests_hardening.sh` から実行。node が無ければスキップ)。
* **ダイヤル横の画面** (Loupedeck Live / Razer Stream Controller。Live S には無い): メイン画面 (480x270) の左端 `x=0..59` と右端 `x=420..479` の列を、ノブ 1 つにつき **60x90** の枠 3 つに分けて使う。左列は上から ノブ 1 (TL)・2 (CL)・3 (BL)、右列は 4 (TR)・5 (CR)・6 (BR)。ノブのエントリに次の項目を足すだけで表示される (すべて省略可。**全部省略した枠は黒のまま**で、既存の設定はそのまま使える)。
  * `label` (UTF-8, 47 バイトまで), `icon` (`name.rgb565`), `bg` (`#RRGGBB`), `label_color` (文字色 `#RRGGBB`, 既定 `#FFFFFF`), `label_size` (`small`/`medium`/`large`, 既定は幅 60px に合わせて `small`), `label_pos` (`top`/`center`/`bottom`, 既定 `center`)。キーと同じ検証・上限。
  * `icon` は **60x90 の RGB565 LE 生データ (10800 バイト)**。キー用 (16200 バイト) と同じアイコン置き場・同じ名前規則で、`POST /api/icons/{name}` はどちらのサイズも受け付ける。**ファイルサイズで用途を判別**し、サイズの合わないファイルは無視する (キー用アイコンを横画面に指定しても出ない)。
  * `bar`: 値を表示するときの形 (`none` = 数字だけ / `horizontal` = 下に横バー (既定) / `vertical` = 右端に縦バー)。値そのものは Berry の `ld.knob_value()` で渡す (設定ファイルには書かない)。
  * ページを切り替えると、ダイヤル横の表示もそのページの内容に切り替わる。再描画は変化した枠だけ (キーと同じ署名方式)。
* **下の丸ボタン (8 個) はページ切替専用**: ボタン `i` (0..7) を押すと、ページ `i` (0 始まり) が存在すればそのページへ切り替える (`page` アクションと同じ実行時の切替で、フラッシュには書かない)。ページが無いボタンを押しても何もしない (ログのみ)。9 ページ目以降には丸ボタンでは行けない (キーの `page` アクションで切り替える)。
  * LED: ページが存在するボタンはそのページの色で点灯する。**アクティブなページのボタンは全輝度、それ以外は 25% に減光** (各チャンネル。点灯チャンネルは暗い色でも消えないよう最低 16 を保つ)。ページが無いボタンは**消灯** (`#000000`)。ページ切替・設定保存・スクリプト再読込・Loupedeck 再接続のたびに更新される。
  * ページの `button_color` (`#RRGGBB`, 省略可): そのページのボタンの色。省略時はページ番号ごとの固定パレット: 0=白 `#FFFFFF`, 1=赤 `#FF0000`, 2=緑 `#00C800`, 3=青 `#0064FF`, 4=黄 `#FFC800`, 5=紫 `#C800FF`, 6=シアン `#00C8C8`, 7=橙 `#FF6400`。Web UI のページ設定で色を選べる (8 個のボタンのプレビュー付き)。
  * 旧 `buttons[]` (`index`/`color`/`action`) は後方互換のため検証には通るが、**アクションも色も無視される**。Web UI では編集できない。
  * スクリプトの `ld.button_color(id, "#RRGGBB")` は実行時オーバーレイとして上に重なる (ページの有無に関係なくその色になる)。`on_button` イベントは従来どおりスクリプトにも届く。
* アクション `type`:
  * `http`: `{method, url, body?, headers?{}, timeout_ms?}` (https は証明書バンドルで検証)
  * `mqtt`: `{topic, payload?, qos?, retain?}` (ブローカーは `mqtt.uri`)
  * `wol`: `{mac, broadcast?}` (UDP 9)
  * `page`: `{page: <index|name>}` または `{delta: +1|-1}`
  * `script`: `{fn, args?[]}` グローバル関数 `fn` を Berry で呼ぶ (下記「スクリプト」)
  * `service`: `{service, op, ...op のパラメータ}` 外部サービスの操作 (例 `{"type":"service","service":"spotify","op":"play_pause"}`)。op とパラメータはサービスのスキーマで検証される (`GET /api/services`)。下記「Spotify」/ [`docs/SERVICES.md`](docs/SERVICES.md)

## スクリプト (Berry)

[Berry](https://github.com/berry-lang/berry) (upstream master `9f6fbc9`, git submodule `components/berry/berry`。v1.1.0 は `json.load` のスタック確保バグ (深いネストでヒープ破壊) を含み、修正を含む tag がまだ無いため master の特定コミットに固定) を組み込み、ノブ・ボタン・タッチ・HTTP の結果に応じた処理やキー表示の更新を書ける。
Web UI の「スクリプト」タブ (または `PUT /api/scripts/main.be`) で編集し、`POST /api/scripts/reload` (UI の「保存して再読込」) で反映する。起動時に `/data/scripts/main.be` があれば自動で読み込む。

### 仕組みと制約

* Berry VM は**専用タスク `script` だけ**が触る。USB/イベントループ側は `xQueueSend(…, 0)` でイベントを積むだけでブロックしない (キュー満杯時は破棄しログに警告)。スクリプト側に該当ハンドラが無いイベントは積みもしない。
* VM のヒープは **PSRAM のみ** (`script_alloc.c`: 内部 RAM へのフォールバックなし) で、上限付きカウントアロケータ経由。上限は menuconfig `LDP_SCRIPT_HEAP_MAX_KB` (既定 2048KB)。超えると Berry が `memory_error` を投げる (スクリプトが `var` でグローバルに溜め込んだ分は reload まで解放されない)。上限の手前に GC 用の余裕 (上限/32) を残す。
* ファイル/OS/`sys`/共有ライブラリ/バイトコード読み書きは**無効** (`berry_conf.h`)。ファイルは `ld.include("name")` (= `/data/scripts/name.be`) だけ。使えるモジュール: `string json math time global gc introspect strict` と `ld` `net` `spotify` (`import` 不要でグローバルとしても見える)。
* **暴走対策 (協調停止。タスクの kill はしない)**:
  1. VM のハートビート (約 16k 命令ごと、命令の境界でのみ実行) が実時間を見て、1 ハンドラあたり `LDP_SCRIPT_BUDGET_MS` (既定 3000ms) を超えると `timeout_error` を投げる (`net.http` 等の待ち時間は数えない)。期限を過ぎている間は**ハートビートのたびに**再度投げる。
  2. `try/except` で握り潰して回り続けても、期限から 500ms 後には VM が最上位の保護呼び出しへ `longjmp` で強制的に戻り、**VM を破棄**する (スクリプトの状態は失われ、`main.be` を自動で再読込。2 回連続、または `main.be` の読み込み中に起きた場合は再読込せずセーフモードへ)。ネイティブ関数の途中では止まらない (命令境界のみ) ので、ロック保持中に止まることはない。
  3. それでもハンドラが戻らない場合 (ネイティブ呼び出しで固まる等) のみ、監視タイマーが `esp_restart()` する (ログに理由を残し、次の起動はセーフモード)。`net.http` 中は猶予を 60 秒に延ばす。
  VM を触るのは `script` タスクだけ (監視タイマーは VM に触らない)。
* **スタック/再帰対策**: `script` タスクのスタックは 32KB 以上 (menuconfig `LDP_SCRIPT_TASK_STACK`, 既定/下限 32768)。Berry は `tostring`/JSON/比較などで C 再帰するため、(a) `ld.include` のネストは 4 段まで (`include_error`)、(b) アロケータがタスクスタックの残りを見張り、残り 8KB を切ると確保に失敗させて Berry の `memory_error` に変換する (巨大にネストしたデータの `str()`、`tostring()` の自己再帰など。再帰の各段で確保が起きることを利用)。確保を伴わない再帰 (ネストしたリストの `==` / `!=`) は、Berry の `be_assert` (`berry_conf.h` で `BE_DEBUG=1` にして有効化) に仕込んだスタック検査で同じ `memory_error` にする。`json.dump` は事前に値の木を走査して **ネスト 32 段超 (循環を含む)・走査 8192 値超・list/map 以外のインスタンス (ユーザー定義 `tostring` がダンプ中に走るため) を `value_error` で拒否**する、(c) Berry の値スタックは `BE_STACK_TOTAL_MAX`、構文解析は `BE_MAX_PARSER_DEPTH`=25 で制限。`json.load` も文字列を事前走査して **ネスト 32 段超を `value_error` で拒否**する (HTTP 応答など外部入力の保護。Berry 本体側の修正も取り込み済み)。
* **セーフモード**: 前回の起動が **panic / ウォッチドッグ (`esp_reset_reason`) でスクリプト実行中に落ちた**場合、または上記の強制停止が繰り返された場合、`main.be` は自動では読み込まれない (RTC_NOINIT の実行中フラグ + NVS に永続化)。Web UI/API は先に起動するので、`main.be` を直すか消して `POST /api/scripts/reload` (ユーザー操作の reload はセーフモードを解除して実行する。再び落ちれば次の起動で再度セーフモード) するか、`POST /api/scripts/safe_mode/clear` で解除する。状態は `GET /api/scripts/log` の `safe_mode` で見える。起動順は Web UI → `ld_init()` → スクリプト読み込み。NVS への保存に失敗した場合 (監視タイマーによる再起動の直前など) は RTC メモリのマーカーが再起動後の起動をセーフモードにする (電源断では消える)。`safe_mode/clear` は NVS に保存できなかったら 500 を返し、セーフモードのまま残る。
* **ヒープ破棄時のデストラクタ**: VM の破棄 (reload/強制停止) では、スクリプトが定義した `deinit` は**呼ばない** (呼ぶと、そこで無限ループ/例外されたときにファームが止まるため)。
* `net.http` は `script` タスク上で同期実行。`timeout_ms` (既定 5s, 最大 15s) は**リクエスト全体**の期限 (DNS・接続・TLS・送信・ヘッダ・本文を含む)。ESP-IDF の `esp_http_client_read()` は内部で recv を繰り返すため、1 バイトずつ少しずつ送るサーバーだと 1 回の呼び出しが期限を超えて続く。そのためリクエストは使い捨ての補助タスク (`script_http`, スタック 12KB) で実行し、`script` タスクは期限で待つのをやめて `status 0` + `"error":"timeout"` を返す (補助タスクは小さな読み取り単位ごとに中止フラグを見て自分で終了し、接続と確保した領域を解放する。期限後に残るのは最大 1 回の読み取り (64 バイト分の recv。ブロック中の recv は IDF 6.0.1 には `esp_http_client_get_socket()` があるが現状は使っておらず中断しないので、その recv の自身のタイムアウトまで生きる) だけ。同時に存在する補助タスクは 2 つまでで、超えると `net.http` は即座に `"error":"busy"` を返す。期限を過ぎてから完了した結果は成功として返さず `timeout` にする)。ホスト環境では実行できず、ファームウェアのビルドでのみ検証している。**実行中は他のイベントが待たされる** (キューに積まれる)。アクションワーカーは経由しないのでデッドロックしない。レスポンスボディは先頭 16KB まで (超過分は切り捨て、エラーではない)。接続/ヘッダ/本文受信の失敗・Content-Length に満たない切断・期限切れ・メモリ不足は `status == 0` と `"error"` で返る (404 などの正常な応答は通常どおり `status` で返る)。
* **ラベル/背景色/ボタン色/明るさの上書きはオーバーレイ**: 設定 (`config.json`) の上に実行時だけ重ね、フラッシュには**書かない**。再起動、`reload` (オーバーレイ全消去) で消える。Web UI で設定を保存しても維持される。キーの上書きはページ番号ごと (省略時は呼んだ時点のアクティブページ)、ボタン色と明るさは全ページ共通。設定にないキーにも表示できる。
* **ダイヤル横の画面の上書き** (`ld.knob_label` / `ld.knob_value`) もキーと同じオーバーレイで、**RAM のみ** (フラッシュ・SD カードには保存しない。保存は #29)。ページ番号ごとに持つので、ページを切り替えるとそのページの上書きが表示される。
* `ld.label` 等で変更すると、**ハンドラ終了時に 1 回**自動で再描画を要求する (描画は既存の署名方式: 変化したキーだけ)。`ld.redraw()` はその場で要求する。要求がイベントキュー満杯で届かなかった場合は「再描画待ち」を保持し、`script` タスクが約 200ms ごとに再試行する。
* 設定済みのアクション (`http` 等) とスクリプトのイベントは**両方**実行される (スクリプトは設定アクションを抑止しない)。

### API リファレンス

`ld` (デバイス)

| 関数 | 説明 |
|---|---|
| `ld.label(key, text [, page])` | キーのラベルを上書き (UTF-8, 47 バイト)。`text` は文字列/数値/bool、`nil`/`""` で空表示 |
| `ld.bg(key, "#RRGGBB" [, page])` | キーの背景色を上書き |
| `ld.knob_label(knob, text [, opts])` | ダイヤル横の画面 (ノブ `knob` = 1..6) のラベルを上書き。`opts` は map: `fg` / `bg` (`"#RRGGBB"`), `icon` (`"name.rgb565"`, `""` で解除), `page` (ページ番号、省略時はアクティブページ)。`opts` に未知のキーを書くと `value_error`。`text`: `nil` は**ラベルを変更しない** (設定のラベルのまま色やアイコンだけ変えられる)、`""` で空表示。47 バイトを超える `text` は反映せず `false` を返す (`ld.label` のように切り詰めない)。値表示中のラベルは 1 行 (長いと `...` で省略)・最大 medium で描く |
| `ld.knob_value(knob, value, min, max [, page])` | ダイヤル横の画面に値 (数字 + `bar` の形のバー) を表示。`value` は整数/実数で、`min`〜`max` の範囲に収めてバーの長さを決める (範囲外は端に張り付く)。`max > min` でなければ `false`。整数値は `42`、小数は `0.5` のように表示。数字が枠に収まらない桁数のときは small、それでも収まらなければ `12.3k` / `1.2M` のような短縮表記にする (`|値| >= 1e9` は `--`)。**値の表示を消すにはスクリプトの `reload` (オーバーレイ全消去) が必要** (設定の保存・再読込では消えない) |
| `ld.redraw([key])` | 再描画を要求 (変化したキーのみ描画される) |
| `ld.button_color(id, "#RRGGBB")` | 丸ボタン (0..7) の LED 色 |
| `ld.vibrate(pattern)` | バイブ (`1` 短, `10` 中, `15` 長) |
| `ld.page(index_or_name)` | ページ切替 (実行時のみ) |
| `ld.brightness(0..10)` | 明るさ |
| `ld.log(msg)` / `print(...)` | ログ (`GET /api/scripts/log`) |
| `ld.tick(ms)` | `on_tick` の周期 (0 で停止, 最小 100)。既定は menuconfig `LDP_SCRIPT_TICK_MS` (1000) |
| `ld.millis()` | 起動からの ms |
| `ld.include("name")` | `/data/scripts/name.be` を読み込んで実行 |

`spotify` (詳細は [`docs/SPOTIFY.md`](docs/SPOTIFY.md))

| 関数 | 説明 |
|---|---|
| `spotify.now_playing()` | `{"title","artist","device","is_playing","shuffle","repeat" [,"volume"]}`。アクティブなデバイスが無い/失敗は `nil` |
| `spotify.cmd(op [, int\|string])` | `service` アクション (Spotify) と同じ `op` を同期実行。第 2 引数は音量/step (整数) または URI・デバイス名 (文字列)。`bool` |
| `spotify.error()` | 直近の失敗理由 |

`net` (ネットワーク)

| 関数 | 説明 |
|---|---|
| `net.http(method, url [, body [, headers [, timeout_ms]]])` | `{"status": int, "body": str}`。通信失敗は `status == 0` と `"error"`。`headers` は map |
| `net.mqtt(topic, payload [, qos [, retain]])` | 共有 MQTT クライアントへ送信 (ブローカーは設定の `mqtt.uri`) |
| `net.wol(mac [, broadcast])` | Wake-on-LAN |

引数は呼び出しごとに検証される: **個数が合わない・型が違うと `type_error`** (使い方がメッセージに入る。以前のように古いスタック値を読むことはない)、値の範囲外 (色が `#RRGGBB` でない、`qos` が 0..2 でない、整数が 32bit 外) は `value_error`。例外はログに出る。戻り値の `bool` は成功/失敗。

イベントハンドラ (定義した関数だけ呼ばれる)

| 関数 | 呼ばれるとき |
|---|---|
| `on_button(id, pressed)` | 丸ボタン `id` 0..7 の押下/離上 |
| `on_knob(id, delta)` | ノブ回転 (`id` 1..6 = ハードウェア ID, `delta` は符号付き) |
| `on_knob_press(id, pressed)` | ノブ押し込み |
| `on_touch(key, kind)` | `kind` = `"start"`/`"move"`/`"end"`、`key` はキー番号 (キー外は -1) |
| `on_page(name, index)` | ページ切替後 (リロード直後にも 1 回呼ばれる)。`name` = ページ名 (文字列、設定の `pages[].name`)、`index` = ページ番号 (整数)。`on_page` 内でページを切り替えるとループするので注意 |
| `on_tick()` | 周期呼び出し |

アクション: `{"type":"script","fn":"toggle_light","args":[1,"on",true]}` — グローバル関数 `toggle_light(1,"on",true)` を呼ぶ (`args` は最大 8 個の数値/文字列/bool/null、オブジェクトと配列は JSON 文字列で渡る。**長さの制限なく切り詰めない** (メモリ不足時はエラーをログに出して呼ばない))。キー/ノブ等のトリガーからは結果を待たず、エラーはログに出る。`POST /api/actions/test` だけは結果を待ち (最大 11 秒)、関数が未定義・例外・強制停止なら 502 とその理由を返す (終わらなければ 504。実行は続き、結果はログで確認)。

### 例 1: ノブで Home Assistant の音量 (HTTP) + ラベルに現在値

```berry
# main.be  (ノブ CR = id 5 で音量, キー 3 に現在値を表示)
import json
var HA = 'https://homeassistant.local:8123'   # https を使うこと (http だと下のトークンが平文で LAN に流れる)
var HDR = {'Authorization': 'Bearer <long-lived token>', 'Content-Type': 'application/json'}
var vol = 30

def set_volume(v)
  var r = net.http('POST', HA + '/api/services/media_player/volume_set',
                   json.dump({'entity_id': 'media_player.living', 'volume_level': v / 100.0}), HDR)
  if r['status'] == 200
    ld.label(3, 'Vol ' + str(v))
  else
    ld.label(3, 'ERR ' + str(r['status']))
  end
end

def on_knob(id, delta)
  if id != 5 return end
  vol += delta * 2
  if vol < 0 vol = 0 end
  if vol > 100 vol = 100 end
  set_volume(vol)
end

ld.label(3, 'Vol ' + str(vol))
```

### 例 2: ボタンで MQTT の照明をトグル + ラベルに状態

```berry
var on = false
def paint()
  ld.label(0, on ? 'Light ON' : 'Light OFF')
  ld.bg(0, on ? '#B08000' : '#202020')
  ld.button_color(0, on ? '#FFC000' : '#000000')
end

def on_button(id, pressed)
  if id != 0 || !pressed return end
  on = !on
  net.mqtt('home/light/set', on ? 'ON' : 'OFF', 0, true)
  ld.vibrate(1)
  paint()
end

paint()
```

キー 0 の押下 (タッチ) にも同じ処理を割り当てたいときは `{"type":"script","fn":"toggle"}` をキーのアクションに設定し、`def toggle() ... end` を定義する。

### 例 3: ダイヤル横の画面に音量バー

```berry
# ノブ CR (id 5, 右列の真ん中) の横の画面に「Vol」と値+バーを出す。設定側で "knobs":[{"index":5,"bar":"horizontal"}] 等を指定しても良い
var vol = 30
ld.knob_label(5, 'Vol', {'fg': '#FFFFFF', 'bg': '#102030'})
ld.knob_value(5, vol, 0, 100)

def on_knob(id, delta)
  if id != 5 return end
  vol += delta * 2
  if vol < 0 vol = 0 end
  if vol > 100 vol = 100 end
  ld.knob_value(5, vol, 0, 100)   # ハンドラ終了時に 1 回だけ再描画される
end
```

### Berry の生成物 (ビルド)

Berry は定数テーブル (`be_const_strtab*.h`, `be_fixed_*.h`) を `tools/coc` (純 Python) で生成する必要がある。このリポジトリは**ビルド時生成**を採用: `components/berry/CMakeLists.txt` が `berry/src` をビルドディレクトリへコピーし、IDF の Python で `coc` を実行してからコンパイルする (Berry のソースや `berry_conf.h` が変われば自動再生成)。生成物をコミットしないので submodule は無改変のまま。ホスト側 (CI) も同じ手順を `components/script/test/run_host_test.sh` で再現する。submodule が無いと CMake が明示的なエラーを出す。Berry のバージョン更新は submodule を進めるだけ (その際は `berry_conf.h` の新しい設定項目と `components/script/test/run_host_test.sh` を確認。`script_vm.c` は GC フラグ値 (`GC_ALLOC`) など Berry 内部に依存している)。

### スクリプトのテスト

```sh
components/script/test/run_host_test.sh   # Berry をホストでビルドして実行 (CI の host-tests でも実行):
                                          #   host_smoke     スタブの ld/net に対するスニペット (README の例を含む)
                                          #   host_hardening 悪性スクリプト集 (include/tostring 再帰, 深い json, メモリ増加上限, 引数不足,
                                          #                  握り潰しループの強制停止, deinit) + アロケータ/ログ/セーフモードの単体テスト。
                                          #                  firmware と同じ 32KB の pthread スタックで実行し、スタック使用量の最大値も検査。
                                          #                  通常ビルドと ASan+UBSan (リークも検出) の両方で実行 (ASAN=0 で後者を省略)
```

## 外部サービス連携 (Spotify)

外部サービスは**サービスレジストリ**に登録して扱う (`{"type":"service","service":"spotify","op":"..."}` アクションと、ノブの**ダイヤルモード**)。Web UI は `GET /api/services` のスキーマから入力欄を作るので、サービスを足しても UI の変更は不要。認可 (OAuth2 PKCE、Client Secret 不要) は Web UI の「連携」タブで行い、トークンは NVS に保存され、`config.json` にも API にも出ない。

Spotify は Web API で、再生・一時停止・次/前・音量・シャッフル・リピート・曲/プレイリストの再生・デバイス切替を PC なしで操作する。**Premium が必要**で、この機器自体は音を出さず、アカウントの Spotify デバイスを操作する。リダイレクト先 `http://127.0.0.1:8888/callback` は開けないので、**ブラウザのアドレスバーの URL を貼り付けて**連携する。Berry からは `spotify.now_playing()` で再生中の曲名などを取得できる。さらに、キーに**再生中のジャケット** (`op: now_playing`)、再生/一時停止・シャッフル等の**アイコン** (ラベルを書かなければ自動)、**曲リストのページ** (`op: track_list_page`: 11 曲のジャケット + 曲名、ノブでページ送り、押した曲をそのリストの中で再生) を出せる。設定例と仕組みは [`docs/SPOTIFY.md`](docs/SPOTIFY.md)。

```json
{ "index": 5, "dial": { "type": "service_dial", "service": "spotify",
    "modes": [ {"mode":"volume","step":2}, {"mode":"track"}, {"mode":"playlist"}, {"mode":"device"}, {"mode":"seek","seconds":10} ] } }
```

(ノブを押すたびに 音量 → 曲送り → プレイリスト → デバイス → シーク と切り替わり、回すと現在のモードを操作する。)

レジストリの設計・サービスの追加手順は [`docs/SERVICES.md`](docs/SERVICES.md)。Spotify のセットアップ、ダイヤルモード、設定例、Berry の例、トラブルシューティングは [`docs/SPOTIFY.md`](docs/SPOTIFY.md)。

## バックアップ / 復元 / 既定に戻す

Web UI の「バックアップ」タブで、キー設定・全スクリプト・全アイコンを 1 つの JSON ファイルに保存 (「バックアップ」)・復元 (「読み込み」) できる。「既定に戻す」はキー設定だけをファームウェアの初期設定に戻す (確認あり)。ラベル用フォント、ログインパスワード、セッション、API トークンは含まれない。

* 連携情報 (Client ID・refresh token。登録済みの全サービス) は**選んだときだけ**含める。含める場合は「パスフレーズで暗号化」(推奨、PBKDF2-HMAC-SHA256 10 万回 + AES-256-GCM。**本体で**暗号化する: Web UI は HTTP 配信でブラウザの `crypto.subtle` が使えないため) か、警告付きで平文かを選ぶ。含めなければ、復元後に「連携」タブで再認可する。
* 復元は先に全体を検査 (ファイルの形式・名前・サイズ、キー設定の検証、連携情報の復号) し、1 つでも不正なら何も書き込まない。通れば確認ダイアログ (削除されるスクリプト・アイコン名を表示) のあと、アイコン→スクリプト→連携情報→キー設定の順に書き込み、最後にファイルに無い本体のスクリプト・アイコンを削除して、結果を項目ごとに表示する。**読み込みはファイルの内容での置き換え**で、元に戻せない。ファイルに連携情報が無ければ本体の連携情報は変更せず、フォントも変更しない。テスト用ファームはバックアップに `main.be` が無いと再読込時に作り直す (docs/BACKUP.md)。
* 形式、暗号化の仕様、セキュリティ上の注意は [`docs/BACKUP.md`](docs/BACKUP.md)。

## ラベル描画と日本語フォント

ラベルは LVGL v9 でオフスクリーン描画する (表示ドライバなし。90x90 の RGB565 バッファに FULL モードで描画し、そのまま `ld_draw_key()` へ渡す。LVGL の RGB565 はメモリ上リトルエンディアンで、スワップ不要)。
LVGL は UI タスクからのみ、内部ミューテックス越しに同期的に呼ぶ (USB コールバックからは呼ばない)。LVGL のタイマ/タスクは使わず `lv_refr_now()` を直接呼ぶ。
再描画は**変更のあったキーだけ**: キーごとに (背景/アイコン名/ラベル/色/サイズ/位置) の署名を持ち、一致すれば描画も USB 転送もしない。再接続、アイコン・フォントの更新時は全キーを再描画する。

内蔵フォント (Montserrat 14/20/28) は **ASCII のみ**。日本語を表示するには TTF をアップロードする:

```sh
# 例: M PLUS 1p / Noto Sans JP を使う文字だけにサブセット化 (pyftsubset)
pyftsubset NotoSansJP-Regular.ttf --text-file=used_chars.txt --output-file=label.ttf
curl -X POST -H 'X-LD-Request: 1' --data-binary @label.ttf http://loupedeck-standalone.local/api/fonts/label.ttf
curl -X DELETE -H 'X-LD-Request: 1' http://loupedeck-standalone.local/api/fonts/label.ttf   # 内蔵フォントに戻す
```

Web UI のキー編集パネルからもアップロード/削除できる。`/data/fonts/label.ttf` が存在すればそれを (LVGL tiny_ttf で、14/20/28px の 3 サイズとして) 使い、無ければ内蔵フォントを使う。TTF に無い文字は内蔵 Montserrat にフォールバックする。

* **メモリ**: TTF ファイル全体を PSRAM に読み込んで保持する (tiny_ttf はデータポインタを直接参照する)。さらにグリフキャッシュが 3 サイズ分 PSRAM に確保される。フル版の Noto Sans JP (数MB) は上限 (3MB) を超えるので、使う文字のサブセットを作ること (数十〜数百KB が目安)。サブセットは LittleFS (4MB) も消費する。
* **対応フォーマット**: TrueType アウトライン (`glyf`+`loca`) の `.ttf` のみ。OpenType-CFF (`OTTO` / `CFF ` / `CFF2`) は拒否される。cmap は Unicode サブテーブル (format 0/4/6/12) が必要。カーニングは無効化している。
* **アップロード時の検証** (サイズ 1KB〜3MB → `render_ttf_check` → 描画と同じローダ (LVGL tiny_ttf) での試行パース。通らなければ 400): stb_truetype が参照するオフセット (sfnt テーブルディレクトリ、cmap の全エンコードレコードと選択サブテーブルの内部カウント・glyphIdArray の到達範囲・参照グリフ ID < numGlyphs、maxp、head の indexToLocFormat、loca の長さ・単調性・glyf 長以内、hhea/hmtx の長さ) がすべて範囲内かを確認し、不正なら拒否する。
* **残存リスク**: 検証は `glyf` 内の個々のグリフデータ (輪郭点数・フラグ・座標) までは解析しない。stb_truetype は悪意あるフォントを想定した設計ではないため、描画時の範囲外読み出しを完全には防げない。**信頼できるフォントだけをアップロードすること** (Web UI/API は LAN 内利用前提)。
* フォントのアップロード/削除後は自動で全キーを再描画する。

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/` | Web UI (単一HTML埋め込み。認証不要) |
| GET | `/api/health`, `/api/auth/status` | 認証不要。`{"ok":true}` / `{state,authenticated,via}` |
| POST | `/api/auth/setup`, `/api/auth/login`, `/api/auth/logout` | 初回パスワード設定 (未設定の間だけ。ボディ `{"password","code"}`、`code` は本体画面の 6 桁) / ログイン `{"password"}` / ログアウト (セッション Cookie) |
| POST | `/api/auth/password` | `{"current","new"}`。要ログイン (トークン不可)。全セッション破棄 |
| GET / POST / DELETE | `/api/auth/tokens`, `/api/auth/tokens/{id}` | API トークンの一覧 / 発行 `{"name"}` (トークンは応答に 1 回だけ) / 無効化。要ログイン (トークン不可) |
| GET / PUT | `/api/config` | 設定の取得 / 検証して保存 (不正なら 400 + `{"error"}`)。保存後に画面を再描画 |
| POST | `/api/config/validate` | 設定 JSON の検証だけ (`PUT` の予行。保存しない)。`{"ok":true}` または 400 `{"error"}` |
| POST | `/api/config/reset` | ボディ `{"confirm":"RESET"}` 必須。キー設定を初期設定に戻す (アイコン・スクリプト・フォント・連携・パスワードは変わらない) |
| POST | `/api/backup/secrets` | 連携情報のバックアップ用。`{"encrypt":false}` または `{"encrypt":true,"passphrase":"..."}` (8〜128 バイト)。平文、または PBKDF2-HMAC-SHA256 + AES-256-GCM の封筒を返す (`docs/BACKUP.md`) |
| POST | `/api/backup/secrets/import` | `{"secrets":{...},"passphrase":"...","dry_run":bool}`。連携情報の検査 / 復元。サービスごとの結果 `results[]` を返す。パスフレーズ違い・改ざんは 400 |
| GET | `/api/state` | IP, Loupedeck 接続状態/モデル/FW, ページ, ヒープ, `storage` (下記) |
| GET | `/api/icons` | アイコン一覧 `[{name,size}]` (`size` が 16200 ならキー用、10800 なら横画面用。Web UI のキー用アイコン選択は 16200 のものだけを出す) |
| GET / POST / DELETE | `/api/icons/{name}` | アイコン取得 / 登録 (ボディは RGB565 LE の生データで、**16200 バイト** (90x90 キー用) か **10800 バイト** (60x90 横画面用)。用途はサイズで決まる) / 削除 |
| GET / POST / DELETE | `/api/fonts/label.ttf` | ラベル用フォントの状態 / 登録 (ボディは TTF 生データ, 1KB〜3MB) / 削除。変更後は全キー再描画 |
| GET | `/api/scripts` | スクリプト一覧 `[{name,size}]` |
| GET / PUT / DELETE | `/api/scripts/{name}.be` | スクリプト取得 (text/plain) / 保存 (ボディはソース, 32KB まで) / 削除 |
| POST | `/api/scripts/reload` | VM を作り直して `main.be` を再実行。`{"ok":true}` または `{"ok":false,"error":"..."}` |
| POST | `/api/scripts/safe_mode/clear` | セーフモードを解除 (次の reload/起動で `main.be` を読む)。`{"ok":true}` |
| GET | `/api/scripts/log?since=N` | 直近の print/エラー (リングバッファ 64 行) `{"next":N,"safe_mode":bool,"lines":[{seq,t,msg}]}`。`since` が最新より大きい (再起動した) 場合は最古の行から返す |
| POST | `/api/actions/test` | `{"action":{...}}` を検証し、アクションワーカー上で実行して結果を返す (最大 11 秒待つ。超えたら 504。アクション自体は裏で続行)。`script` タイプはスクリプトタスクでの関数の実行結果を待ち、関数が未定義・例外・強制停止なら 502 とその理由を返す |
| GET | `/api/services` | サービスのスキーマ (op・モード・パラメータ) と状態 `status:{linked, client_id_set, client_id, auth_pending, last_error}` (トークン類は返さない) |
| POST | `/api/services/<id>/client` | `{"client_id":"..."}` を NVS に保存 (変更すると連携解除) |
| POST | `/api/services/<id>/auth/start` | 認可 URL `{"url":"..."}` を返す |
| POST | `/api/services/<id>/auth/finish` | `{"input":"<貼り付けた URL または code>"}` でトークン交換 (最大 14 秒待つ) |
| POST | `/api/services/<id>/unlink` | 連携解除 (refresh token を消す) |
| POST | `/api/storage/format` | フラッシュ (LittleFS) を全消去して初期設定で作り直す。ボディ `{"confirm":"FORMAT"}` 必須。設定・アイコン・フォント・スクリプトが全て消える (認証情報は NVS にあり消えない) |

アイコン名は `[A-Za-z0-9_-]{1,32}.rgb565` (`{name}` に拡張子が無ければ自動付与)。Web UI はブラウザ上で画像を 90x90 の RGB565 LE に変換してアップロードする。
**認証 (#14, #21)**: `/` ・`/api/health`・`/api/auth/status`・ログイン系以外は**すべて認証必須** (読み取りの GET も)。ブラウザは Web UI でパスワードログイン (初回は設定画面で、Loupedeck の画面に出る 6 桁のコードが必要。パスワードは 12 文字以上、半角英数字と記号のみ)、スクリプトや PC アプリは「アカウント」タブで名前付きトークンを発行して `Authorization: Bearer <token>` で呼ぶ。仕様・保存形式・パスワードを忘れたときの物理リセット手順は [docs/AUTH.md](docs/AUTH.md)。通信は当面 HTTP (LAN 内前提) なので、盗聴され得ることには変わりない。スクリプトに書いた外部サービスのトークンは、API にログインできる人だけが読める。

```sh
curl -H 'Authorization: Bearer ldt_...' http://loupedeck-standalone.local/api/config
```

### 状態変更リクエストの CSRF 対策 (必須ヘッダ)

`POST` / `PUT` / `DELETE` は、**ブラウザ (Cookie) からの要求では カスタムヘッダ `X-LD-Request: 1`** が必須で、無いと `403 Forbidden` を返す (**Bearer トークンの要求は Cookie が付かない限り免除**。下の curl の例は Cookie 認証/ヘッダ付きの場合)。ブラウザは別オリジンのページからこのヘッダを付けるには CORS プリフライトが必要で、本機は CORS を許可しないため、LAN 内の他サイトの悪意あるページからの `text/plain` 等の単純リクエストによる操作 (アクションの実行、スクリプト/アイコン/フォントの書き換え、`scripts/reload`) を防げる。さらに `Origin` ヘッダがある場合は `Host` と一致 (ホスト名[:ポート]) しなければ 403 にする (`Origin: null` も拒否)。`Origin` が無い (curl など) 場合はヘッダのみ検査する。Web UI は全リクエストにヘッダを付けて送る。`GET` は変更を伴わないので対象外。

```sh
curl -X PUT   -H 'X-LD-Request: 1' -H 'Content-Type: application/json' --data-binary @config.json http://loupedeck-standalone.local/api/config
curl -X POST  -H 'X-LD-Request: 1' --data '{"action":{"type":"http","url":"http://example.com/"}}' http://loupedeck-standalone.local/api/actions/test
curl -X POST  -H 'X-LD-Request: 1' --data '{"confirm":"FORMAT"}' http://loupedeck-standalone.local/api/storage/format
```

CSRF 対策は認証と組み合わせて働く (Cookie で認証した変更操作は必ずこの検査を通る)。

### リクエストの制限

* JSON ボディ (`/api/config`, `/api/actions/test`, `/api/storage/format`) と起動時に読む `config.json` は、パース前に括弧のネスト深さを反復的に走査し、**16 段を超えると 400** (深いネストによる httpd スタック枯渇対策)。文字列内の括弧は数えない。httpd タスクのスタックは 16KB。
* ボディ受信は、無通信 (10 秒) が連続 3 回、またはボディ全体が 30 秒 (フォントは 120 秒) を超えると中断し `408 Request Timeout` + `Connection: close` を返す。1 本の低速/無言の接続が httpd (単一ワーカー) を占有し続けることはない。
* http アクションの `timeout_ms` は最大 10000 (10 秒) に丸める (未指定は 5000)。

### フラッシュの扱い (config.json の保護)

* 設定が不正 (パース/検証失敗) の場合、旧ファイルを **`/data/config.json.bad`** に退避 (最新の 1 つだけ保持) してから初期設定を書く。以前はバックアップなしで上書きしていた。`GET /api/state` の `storage.config_recovered` / `storage.config_bad_saved` で分かる (Web UI にも警告を出す)。`.bad` は `GET` API では取得できないので、必要なら `POST /api/storage/format` の前に別手段 (シリアル/イメージ吸い出し) で回収する。
* LittleFS のマウントは **自動フォーマットしない** (`format_if_mount_failed=false`)。一時的な失敗でも全消去されないよう 1 回リトライし、それでも失敗した場合は初期設定を **RAM 上だけ**で使って起動を続ける (何も保存されない。`/api/state` の `storage.mounted=false`, `storage.degraded=true`, `storage.note` に理由)。パーティションが完全に未書き込み (全 0xFF、初回起動) の場合だけ自動でフォーマットする。復旧するには `POST /api/storage/format` を明示的に呼ぶ。

`/api/state` の `storage` 例: `{"mounted":true,"degraded":false,"config_recovered":false,"config_bad_saved":false,"blank_formatted":false,"note":""}`

## C API (`components/loupedeck`)

```c
ld_init();                                  // USB host + 自動(再)接続
ld_set_brightness(0..10);
ld_set_button_color(button_index, r, g, b);
ld_draw_rect(x, y, w, h, rgb565_le_buf);    // 絶対座標 (480x270)
ld_draw_key(index, rgb565_90x90);
ld_draw_side(knob_id /*1..6*/, rgb565_60x90);  // ダイヤル横の画面 (Live のみ。位置は ld_side_slot())
ld_vibrate(0x01);
// イベント: LD_EVENT / LD_EVT_{CONNECTED,DISCONNECTED,BUTTON,KNOB,TOUCH}
```

プロトコル層のホストテスト: `gcc -Icomponents/loupedeck/include components/loupedeck/test/test_proto.c components/loupedeck/ld_proto.c -o /tmp/t && /tmp/t`

## ステータス / 未検証事項

* **実機未検証**。プロトコルは上流ソースとテストベクタから実装 (`docs/PROTOCOL.md`)。ソース中の `// VERIFY:` を参照。
* スクリプト (Berry): ビルドとホストの煙テスト (スタブ `ld`/`net`) のみ。実機での動作、PSRAM 使用量、`net.http` の実通信、協調停止/強制停止・セーフモード (RTC_NOINIT + NVS)・`esp_restart` フォールバック・スタックガード (32KB で十分か、RISC-V での実使用量) は**ホストでのみ検証** (実機未検証)。
* ダイヤル横の画面 (#31): 座標計算 (`ld_side_slot`)・バー長/値の整形・設定検証・`ld.knob_*` の引数検証はホストテスト済み。**左右 60px の列が実機で指定位置 (x=0 / x=420) に出ること、ノブ ID と画面位置の対応 (1..3 が左列の上から、4..6 が右列の上から)、60x90 アイコンとバー/数字の見た目・可読性、複数 FRAMEBUFF 後の単一 DRAW での反映は実機未検証** (`hw-verify`、REQ-0028)。
* ラベル描画 (LVGL) はホスト上でも実機上でも**画像を目視確認していない** (ビルドのみ確認)。PSRAM 上の LVGL/TTF のメモリ使用量・描画時間も未計測。
* 堅牢化 (`fix/hardening`) の実機未検証項目: USB 切断/`CDC_ACM_HOST_ERROR`/ack 連続失敗時の自動再接続、遅延 ack の誤マッチ防止、`/api/actions/test` のワーカー待ち、LittleFS マウント失敗時のデグレード動作と `.bad` 退避、TTF アップロード時のパーサ検証 (PSRAM/スタック消費) はホストでは検証できず、実機で確認が必要。
* 主な VERIFY: CDC-ACM インターフェース番号と 256000bps ライン設定の要否、DTR/RTS、P4 の USB OTG (HS/FS) と VBUS、複数 FRAMEBUFF 後の単一 DRAW、126〜255 バイトペイロードのフレーム形式、Ethernet ピン。

## ロードマップ

* ~~Phase 3: LVGL でキーのラベル描画~~ (実装済み。実機未検証)
* ~~Phase 4: 組み込みスクリプト (Berry)~~ (実装済み。実機未検証)
* OTA (パーティションは余白あり)、Web UI 認証、複数アクション/マクロ、Live S 向けグリッド編集、オーバーレイの SD 保存 (#29)
