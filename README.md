# loupedeck-standalone

> 非公式プロジェクト。Loupedeck は Logitech の商標です。

Loupedeck Live (USB) を **ESP32-P4** に接続し、ネットワーク越しに使える**完全スタンドアロン**のデバイスにする ESP-IDF (v5.4+) ファームウェア。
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
  | PHY アドレス | 1 |
  | RMII REF_CLK | GPIO50 (P4が出力) |

  これは ESP32-P4-Function-EV-Board の値で、Waveshare ボードの回路図/Wiki との照合は**未実施 (TODO)**。リンクが上がらない場合はまずここを疑う。
* チップリビジョン: ESP-IDF 5.4.x は P4 のリビジョン v1.x 向け。v3.x チップ (量産品) は ESP-IDF 5.5 以降が必要 (VERIFY)。

## ビルド / 書き込み

```sh
git clone --recurse-submodules <repo>   # Berry は git submodule (既存クローンは: git submodule update --init --recursive)
. $IDF_PATH/export.sh          # ESP-IDF v5.4.1 以上
idf.py set-target esp32p4
idf.py build                   # 初回は managed components をレジストリから取得
idf.py -p /dev/ttyUSBx flash monitor
```

managed components (`idf_component.yml`): `espressif/usb_host_cdc_acm`, `joltwallet/littlefs`, `espressif/mdns`, `lvgl/lvgl` (^9.2, 9.2.2 でビルド確認)。
パーティション (16MB): nvs / phy_init / factory 3MB / littlefs 4MB (`partitions.csv`)。残りの約9MBは OTA 用に空けてある。

起動後、DHCP で IP を取得し、`http://loupedeck-standalone.local/` (mDNS) で Web UI にアクセスできる。

> **ホスト名について**: mDNS / DHCP のホスト名は `idf.py menuconfig` → `Loupedeck-Standalone Ethernet` → `LDP_HOSTNAME` (既定 `loupedeck-standalone`) で決まる。カスタムのホスト名を使う場合や、古い `sdkconfig` (旧名称 `loupedeck-p4` など) を引き継いでビルドする場合は、**ビルド・書き込みの前に** `LDP_HOSTNAME` を確認/変更すること。`sdkconfig` に保存済みの値が優先されるため、既定値を変えても反映されず、上記 URL で接続できないことがある (その場合は `idf.py menuconfig` で直すか `sdkconfig` を削除して `idf.py set-target esp32p4` からやり直す)。

## 構成

| ディレクトリ | 役割 |
|---|---|
| `main/` | `app_main`: NVS, event loop, 各コンポーネント初期化、イベント配線、UIタスク |
| `components/loupedeck/` | USBホスト + CDC-ACM、ハンドシェイク、0x82フレーミング、RX再構成、API、イベント |
| `components/netif_eth/` | 内蔵EMAC + IP101、DHCP、mDNS (`loupedeck-standalone`) |
| `components/config/` | LittleFS (`/data`)、`config.json`、検証、原子的保存、アイコン保管 |
| `components/actions/` | アクションレジストリ (`http`, `mqtt`, `wol`, `page`) とワーカータスク |
| `components/berry/` | Berry 言語 (git submodule, v1.1.0) のラッパー。`berry_conf.h` とビルド時の定数テーブル生成 |
| `components/script/` | スクリプト実行: 専用タスク、`ld`/`net` モジュール、`script` アクション、スクリプト保存 |
| `components/render/` | 90x90 RGB565 キー画像の合成 (背景色 + アイコン + LVGL v9 によるラベル) |
| `components/webui/` | REST API と埋め込み Web エディタ |
| `docs/PROTOCOL.md` | プロトコルの調査結果 (上流 foxxyz/loupedeck の行番号つき) |

スレッド方針: USB の受信コールバックは**ブロックしない** (イベントを `esp_event_post(..., 0)` するだけ)。アクションは専用ワーカータスク、描画は UI タスクで実行する。

## 設定 (`/data/config.json`)

```json
{
  "brightness": 6,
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
                    "press": { "type": "page", "delta": 1 } }
    ],
    "buttons": [ { "index": 0, "color": "#FF0000", "action": { "type": "wol", "mac": "aa:bb:cc:dd:ee:ff" } } ]
  }]
}
```

* `brightness`: 0..10。`active_page` は起動時のページ (ページ切替は実行時のみでフラッシュには書かない)。
* キー `index`: 0..11 (Live、行優先 4x3)。キーは**タップ(タッチ開始)**で `action` を実行。
* キーのラベル (`label`, UTF-8 で 47 バイトまで): `label_color` (`#RRGGBB`, 既定 `#FFFFFF`)、`label_size` (`small`/`medium`/`large` = Montserrat 14/20/28 px, 既定 `medium`)、`label_pos` (`top`/`center`/`bottom`, 既定 `center`)。長いラベルは 86px 幅で折り返す。アイコンがある場合は文字の背後に半透明の黒を敷く。
* ノブ `index` はハードウェアID: 1=TL, 2=CL, 3=BL, 4=TR, 5=CR, 6=BR。`cw`/`ccw` は回転、`press` は押し込み。
* ボタン `index`: 0..7 (下の丸ボタン)。`color` で LED 色。
* アクション `type`:
  * `http`: `{method, url, body?, headers?{}, timeout_ms?}` (https は証明書バンドルで検証)
  * `mqtt`: `{topic, payload?, qos?, retain?}` (ブローカーは `mqtt.uri`)
  * `wol`: `{mac, broadcast?}` (UDP 9)
  * `page`: `{page: <index|name>}` または `{delta: +1|-1}`
  * `script`: `{fn, args?[]}` グローバル関数 `fn` を Berry で呼ぶ (下記「スクリプト」)

## スクリプト (Berry)

[Berry](https://github.com/berry-lang/berry) (v1.1.0, git submodule `components/berry/berry`) を組み込み、ノブ・ボタン・タッチ・HTTP の結果に応じた処理やキー表示の更新を書ける。
Web UI の「スクリプト」タブ (または `PUT /api/scripts/main.be`) で編集し、`POST /api/scripts/reload` (UI の「保存して再読込」) で反映する。起動時に `/data/scripts/main.be` があれば自動で読み込む。

### 仕組みと制約

* Berry VM は**専用タスク `script` だけ**が触る。USB/イベントループ側は `xQueueSend(…, 0)` でイベントを積むだけでブロックしない (キュー満杯時は破棄しログに警告)。スクリプト側に該当ハンドラが無いイベントは積みもしない。
* VM のヒープは **PSRAM** (`ld_be_malloc` → `MALLOC_CAP_SPIRAM`、確保できなければ内部 RAM)。
* ファイル/OS/`sys`/共有ライブラリ/バイトコード読み書きは**無効** (`berry_conf.h`)。ファイルは `ld.include("name")` (= `/data/scripts/name.be`) だけ。使えるモジュール: `string json math time global gc introspect strict` と `ld` `net` (`import` 不要でグローバルとしても見える)。
* **暴走対策**: VM のハートビート (約 16k 命令ごと) で実時間を見て、1 ハンドラあたり `LDP_SCRIPT_BUDGET_MS` (既定 3000ms, menuconfig `Loupedeck-Standalone Script`) を超えると `timeout_error` を投げる (`net.http` 等の待ち時間は数えない)。`try/except` で握り潰して回り続ける悪質なスクリプトは、1 秒周期の監視タイマーが検知して `script` タスクを kill し、VM を作り直して `main.be` を再読込する (VM のメモリはリーク。`main.be` の読み込み中に固まった場合は自動再読込せず、修正後に手動 reload)。
* `net.http` は `script` タスク上で同期実行 (タイムアウト既定 5s, 最大 15s)。**実行中は他のイベントが待たされる** (キューに積まれる)。アクションワーカーは経由しないのでデッドロックしない。レスポンスボディは先頭 16KB まで。
* **ラベル/背景色/ボタン色/明るさの上書きはオーバーレイ**: 設定 (`config.json`) の上に実行時だけ重ね、フラッシュには**書かない**。再起動、`reload` (オーバーレイ全消去) で消える。Web UI で設定を保存しても維持される。キーの上書きはページ番号ごと (省略時は呼んだ時点のアクティブページ)、ボタン色と明るさは全ページ共通。設定にないキーにも表示できる。
* `ld.label` 等で変更すると、**ハンドラ終了時に 1 回**自動で再描画を要求する (描画は既存の署名方式: 変化したキーだけ)。`ld.redraw()` はその場で要求する。
* 設定済みのアクション (`http` 等) とスクリプトのイベントは**両方**実行される (スクリプトは設定アクションを抑止しない)。

### API リファレンス

`ld` (デバイス)

| 関数 | 説明 |
|---|---|
| `ld.label(key, text [, page])` | キーのラベルを上書き (UTF-8, 47 バイト)。`nil`/`""` で空表示 |
| `ld.bg(key, "#RRGGBB" [, page])` | キーの背景色を上書き |
| `ld.redraw([key])` | 再描画を要求 (変化したキーのみ描画される) |
| `ld.button_color(id, "#RRGGBB")` | 丸ボタン (0..7) の LED 色 |
| `ld.vibrate(pattern)` | バイブ (`1` 短, `10` 中, `15` 長) |
| `ld.page(index_or_name)` | ページ切替 (実行時のみ) |
| `ld.brightness(0..10)` | 明るさ |
| `ld.log(msg)` / `print(...)` | ログ (`GET /api/scripts/log`) |
| `ld.tick(ms)` | `on_tick` の周期 (0 で停止, 最小 100)。既定は menuconfig `LDP_SCRIPT_TICK_MS` (1000) |
| `ld.millis()` | 起動からの ms |
| `ld.include("name")` | `/data/scripts/name.be` を読み込んで実行 |

`net` (ネットワーク)

| 関数 | 説明 |
|---|---|
| `net.http(method, url [, body [, headers [, timeout_ms]]])` | `{"status": int, "body": str}`。通信失敗は `status == 0` と `"error"`。`headers` は map |
| `net.mqtt(topic, payload [, qos [, retain]])` | 共有 MQTT クライアントへ送信 (ブローカーは設定の `mqtt.uri`) |
| `net.wol(mac [, broadcast])` | Wake-on-LAN |

引数エラーは Berry の例外 (ログに出る)。戻り値の `bool` は成功/失敗。

イベントハンドラ (定義した関数だけ呼ばれる)

| 関数 | 呼ばれるとき |
|---|---|
| `on_button(id, pressed)` | 丸ボタン `id` 0..7 の押下/離上 |
| `on_knob(id, delta)` | ノブ回転 (`id` 1..6 = ハードウェア ID, `delta` は符号付き) |
| `on_knob_press(id, pressed)` | ノブ押し込み |
| `on_touch(key, kind)` | `kind` = `"start"`/`"move"`/`"end"`、`key` はキー番号 (キー外は -1) |
| `on_page(name)` | ページ切替後 (リロード直後にも 1 回呼ばれる)。`on_page` 内でページを切り替えるとループするので注意 |
| `on_tick()` | 周期呼び出し |

アクション: `{"type":"script","fn":"toggle_light","args":[1,"on",true]}` — グローバル関数 `toggle_light(1,"on",true)` を呼ぶ (`args` は数値/文字列/bool/null、オブジェクトと配列は JSON 文字列で渡る。各 63 バイトまで)。結果は待たず、エラーはログに出る。

### 例 1: ノブで Home Assistant の音量 (HTTP) + ラベルに現在値

```berry
# main.be  (ノブ CR = id 5 で音量, キー 3 に現在値を表示)
import json
var HA = 'http://homeassistant.local:8123'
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

### Berry の生成物 (ビルド)

Berry は定数テーブル (`be_const_strtab*.h`, `be_fixed_*.h`) を `tools/coc` (純 Python) で生成する必要がある。このリポジトリは**ビルド時生成**を採用: `components/berry/CMakeLists.txt` が `berry/src` をビルドディレクトリへコピーし、IDF の Python で `coc` を実行してからコンパイルする (Berry のソースや `berry_conf.h` が変われば自動再生成)。生成物をコミットしないので submodule は無改変のまま。ホスト側 (CI) も同じ手順を `components/script/test/run_host_test.sh` で再現する。submodule が無いと CMake が明示的なエラーを出す。Berry のバージョン更新は submodule を別タグへ進めるだけ。

### スクリプトのテスト

```sh
components/script/test/run_host_test.sh   # Berry をホストでビルドし、スタブの ld/net に対してスニペットを実行 (CI の host-tests でも実行)
```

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
* OpenType-CFF (`OTTO`) は tiny_ttf (stb_truetype) の対応が限定的なので、TrueType アウトライン (`.ttf`) を推奨。
* フォントのアップロード/削除後は自動で全キーを再描画する。
* **アップロード時の検証**: サイズ (1KB〜3MB)、sfnt ヘッダ/テーブルディレクトリの整合 (マジック、テーブル数、各テーブルがファイル内、cmap/head/hhea/hmtx/maxp と glyf+loca または CFF の存在)、さらに描画に使うのと同じパーサ (LVGL tiny_ttf = stb_truetype) で一度パースできることを確認し、通らなければ保存せず 400 を返す。受信は 1 回あたりの無通信を最大 3 回 (10 秒 x 3) まで、全体 120 秒で打ち切り、`408 Request Timeout` を返す。
* **残存リスク (信頼できないフォントは使わないこと)**: stb_truetype は悪意あるフォントに対して堅牢化されていない (公式にも「信頼できないフォントには使うな」とされている)。アップロード時の検証はヘッダ/テーブルの破損を弾くだけで、グリフごとの細工 (描画時に初めて読まれる領域) までは防げない。細工された TTF による描画時のクラッシュ/メモリ破壊の可能性は残るため、フォントは自分で作成/入手元を確認したものだけをアップロードする。再起動後も同じ TTF を再度読み込むためクラッシュを繰り返す可能性があり、その場合は起動直後に `DELETE /api/fonts/label.ttf` を送るか、間に合わなければ `idf.py erase-flash` が必要になる。

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/` | Web UI (単一HTML埋め込み) |
| GET / PUT | `/api/config` | 設定の取得 / 検証して保存 (不正なら 400 + `{"error"}`)。保存後に画面を再描画 |
| GET | `/api/state` | IP, Loupedeck 接続状態/モデル/FW, ページ, ヒープ, `storage` (下記) |
| GET | `/api/icons` | アイコン一覧 |
| GET / POST / DELETE | `/api/icons/{name}` | アイコン取得 / 登録 (ボディは **16200バイト** の RGB565 LE 90x90 生データ) / 削除 |
| GET / POST / DELETE | `/api/fonts/label.ttf` | ラベル用フォントの状態 / 登録 (ボディは TTF 生データ, 1KB〜3MB) / 削除。変更後は全キー再描画 |
| GET | `/api/scripts` | スクリプト一覧 `[{name,size}]` |
| GET / PUT / DELETE | `/api/scripts/{name}.be` | スクリプト取得 (text/plain) / 保存 (ボディはソース, 32KB まで) / 削除 |
| POST | `/api/scripts/reload` | VM を作り直して `main.be` を再実行。`{"ok":true}` または `{"ok":false,"error":"..."}` |
| GET | `/api/scripts/log?since=N` | 直近の print/エラー (リングバッファ 64 行) `{"next":N,"lines":[{seq,t,msg}]}` |
| POST | `/api/actions/test` | `{"action":{...}}` を検証し、アクションワーカー上で実行して結果を返す (最大 11 秒待つ。超えたら 504。アクション自体は裏で続行) |
| POST | `/api/storage/format` | フラッシュ (LittleFS) を全消去して初期設定で作り直す。ボディ `{"confirm":"FORMAT"}` 必須。設定・アイコン・フォント・スクリプトが全て消える |

アイコン名は `[A-Za-z0-9_-]{1,32}.rgb565` (`{name}` に拡張子が無ければ自動付与)。Web UI はブラウザ上で画像を 90x90 の RGB565 LE に変換してアップロードする。
**認証は未実装**: 信頼できる LAN 内でのみ使うこと。

### 状態変更リクエストの CSRF 対策 (必須ヘッダ)

`POST` / `PUT` / `DELETE` は全て **カスタムヘッダ `X-LD-Request: 1`** が必須で、無いと `403 Forbidden` を返す。ブラウザは別オリジンのページからこのヘッダを付けるには CORS プリフライトが必要で、本機は CORS を許可しないため、LAN 内の他サイトの悪意あるページからの `text/plain` 等の単純リクエストによる操作 (アクションの実行、スクリプト/アイコン/フォントの書き換え、`scripts/reload`) を防げる。さらに `Origin` ヘッダがある場合は `Host` と一致 (ホスト名[:ポート]) しなければ 403 にする (`Origin: null` も拒否)。`Origin` が無い (curl など) 場合はヘッダのみ検査する。Web UI は全リクエストにヘッダを付けて送る。`GET` は変更を伴わないので対象外。

```sh
curl -X PUT   -H 'X-LD-Request: 1' -H 'Content-Type: application/json' --data-binary @config.json http://loupedeck-standalone.local/api/config
curl -X POST  -H 'X-LD-Request: 1' --data '{"action":{"type":"http","url":"http://example.com/"}}' http://loupedeck-standalone.local/api/actions/test
curl -X POST  -H 'X-LD-Request: 1' --data '{"confirm":"FORMAT"}' http://loupedeck-standalone.local/api/storage/format
```

これは認証ではない。LAN 内の任意のホスト (curl 等) は引き続き全 API を使える。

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
ld_vibrate(0x01);
// イベント: LD_EVENT / LD_EVT_{CONNECTED,DISCONNECTED,BUTTON,KNOB,TOUCH}
```

プロトコル層のホストテスト: `gcc -Icomponents/loupedeck/include components/loupedeck/test/test_proto.c components/loupedeck/ld_proto.c -o /tmp/t && /tmp/t`

## ステータス / 未検証事項

* **実機未検証**。プロトコルは上流ソースとテストベクタから実装 (`docs/PROTOCOL.md`)。ソース中の `// VERIFY:` を参照。
* スクリプト (Berry): ビルドとホストの煙テスト (スタブ `ld`/`net`) のみ。実機での動作、PSRAM 使用量、`net.http` の実通信、暴走スクリプトの kill/復帰は未検証。
* ラベル描画 (LVGL) はホスト上でも実機上でも**画像を目視確認していない** (ビルドのみ確認)。PSRAM 上の LVGL/TTF のメモリ使用量・描画時間も未計測。
* 堅牢化 (`fix/hardening`) の実機未検証項目: USB 切断/`CDC_ACM_HOST_ERROR`/ack 連続失敗時の自動再接続、遅延 ack の誤マッチ防止、`/api/actions/test` のワーカー待ち、LittleFS マウント失敗時のデグレード動作と `.bad` 退避、TTF アップロード時のパーサ検証 (PSRAM/スタック消費) はホストでは検証できず、実機で確認が必要。
* 主な VERIFY: CDC-ACM インターフェース番号と 256000bps ライン設定の要否、DTR/RTS、P4 の USB OTG (HS/FS) と VBUS、複数 FRAMEBUFF 後の単一 DRAW、126〜255 バイトペイロードのフレーム形式、Ethernet ピン。

## ロードマップ

* ~~Phase 3: LVGL でキーのラベル描画~~ (実装済み。実機未検証)
* ~~Phase 4: 組み込みスクリプト (Berry)~~ (実装済み。実機未検証)
* OTA (パーティションは余白あり)、Web UI 認証、複数アクション/マクロ、Live S 向けグリッド編集、ノブ画面
