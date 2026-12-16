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
. $IDF_PATH/export.sh          # ESP-IDF v5.4.1 以上
idf.py set-target esp32p4
idf.py build                   # 初回は managed components をレジストリから取得
idf.py -p /dev/ttyUSBx flash monitor
```

managed components (`idf_component.yml`): `espressif/usb_host_cdc_acm`, `joltwallet/littlefs`, `espressif/mdns`。
パーティション (16MB): nvs / phy_init / factory 3MB / littlefs 4MB (`partitions.csv`)。残りの約9MBは OTA 用に空けてある。

起動後、DHCP で IP を取得し、`http://loupedeck-standalone.local/` (mDNS) で Web UI にアクセスできる。

## 構成

| ディレクトリ | 役割 |
|---|---|
| `main/` | `app_main`: NVS, event loop, 各コンポーネント初期化、イベント配線、UIタスク |
| `components/loupedeck/` | USBホスト + CDC-ACM、ハンドシェイク、0x82フレーミング、RX再構成、API、イベント |
| `components/netif_eth/` | 内蔵EMAC + IP101、DHCP、mDNS (`loupedeck-standalone`) |
| `components/config/` | LittleFS (`/data`)、`config.json`、検証、原子的保存、アイコン保管 |
| `components/actions/` | アクションレジストリ (`http`, `mqtt`, `wol`, `page`, `script`=スタブ) とワーカータスク |
| `components/render/` | 90x90 RGB565 キー画像の合成 (背景色 + アイコン) |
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
* ノブ `index` はハードウェアID: 1=TL, 2=CL, 3=BL, 4=TR, 5=CR, 6=BR。`cw`/`ccw` は回転、`press` は押し込み。
* ボタン `index`: 0..7 (下の丸ボタン)。`color` で LED 色。
* アクション `type`:
  * `http`: `{method, url, body?, headers?{}, timeout_ms?}` (https は証明書バンドルで検証)
  * `mqtt`: `{topic, payload?, qos?, retain?}` (ブローカーは `mqtt.uri`)
  * `wol`: `{mac, broadcast?}` (UDP 9)
  * `page`: `{page: <index|name>}` または `{delta: +1|-1}`
  * `script`: スタブ (Phase 4)

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/` | Web UI (単一HTML埋め込み) |
| GET / PUT | `/api/config` | 設定の取得 / 検証して保存 (不正なら 400 + `{"error"}`)。保存後に画面を再描画 |
| GET | `/api/state` | IP, Loupedeck 接続状態/モデル/FW, ページ, ヒープ |
| GET | `/api/icons` | アイコン一覧 |
| GET / POST / DELETE | `/api/icons/{name}` | アイコン取得 / 登録 (ボディは **16200バイト** の RGB565 LE 90x90 生データ) / 削除 |
| POST | `/api/actions/test` | `{"action":{...}}` を検証して同期実行 |

アイコン名は `[A-Za-z0-9_-]{1,32}.rgb565` (`{name}` に拡張子が無ければ自動付与)。Web UI はブラウザ上で画像を 90x90 の RGB565 LE に変換してアップロードする。
**認証は未実装**: 信頼できる LAN 内でのみ使うこと。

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
* 主な VERIFY: CDC-ACM インターフェース番号と 256000bps ライン設定の要否、DTR/RTS、P4 の USB OTG (HS/FS) と VBUS、複数 FRAMEBUFF 後の単一 DRAW、126〜255 バイトペイロードのフレーム形式、Ethernet ピン。

## ロードマップ

* **Phase 3**: LVGL でキーのラベル描画 (`render_key` に TODO あり。現状ラベルは Web UI でのみ表示)
* **Phase 4**: Berry / Lua 等の組み込みスクリプト (`components/actions/act_script.c` に拡張ポイント。別コンポーネントで `type:"script"` を `actions_register()` すれば置換される)
* OTA (パーティションは余白あり)、Web UI 認証、複数アクション/マクロ、Live S 向けグリッド編集、ノブ画面
