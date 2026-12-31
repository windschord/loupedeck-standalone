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
* **重要: USB-A ポートの VBUS に 5V が供給されること。** ボードによっては USB 5V 出力が電源経路/ジャンパ/スイッチ経由になっている。手元の実機では、給電ハブなどを挟まず USB-A に直結して Loupedeck Live が動くことを確認した (2026-12-23、確認用PR #68 の版)。別のボードでは回路図で確認すること。電源は Ethernet PoE でなく USB-C 等から十分な電流 (Loupedeck + ボードで 1A 目安) を確保する。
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
* **SD カード (必須)**: 本体の TF カードスロットに FAT32 のカードを挿す。カードがないと起動せず、キー上に「SDカードを挿してください」と表示し、挿すと自動で再起動する。FAT 以外のカード (exFAT、未フォーマット) では「SDカードを読めません FAT32でフォーマットしてください」と表示する。接触不良などで中身を読み取れない時は、カードが無事かもしれないのでフォーマットは勧めず「挿してください」のほうを出す。ファームウェアがカードをフォーマットすることはない。64GB 以上のカードは出荷時 exFAT が多い。パーティション表は MBR (市販のカードの標準) に限る。GUID (GPT) のカードは中身が FAT32 でもフォーマットを求める表示になる。ピン (Kconfig `Loupedeck-Standalone SD card`):

  | 項目 | 既定値 |
  |---|---|
  | CLK / CMD | GPIO43 / GPIO44 |
  | D0 / D1 / D2 / D3 | GPIO39 / GPIO40 / GPIO41 / GPIO42 |
  | カード電源スイッチ (Low で ON) | GPIO45 |
  | I/O 電源 | 内蔵 LDO チャネル 4 (3.3V) |

  [Waveshare の回路図](https://files.waveshare.com/wiki/ESP32-P4-ETH/ESP32-P4-ETH-datasheet.pdf)で確認した値。カード検出ピンは配線されていない。実機でマウントできることを確認した (2026-12-23、PR #68 の版)。
* チップリビジョン: ESP32-P4 rev v3.x のみ対応 (rev v1.x は非対応、2026-12-18 決定)。実機の Waveshare ESP32-P4-ETH は rev v3.2。ESP-IDF 6.0.1 の既定の最小リビジョン (`CONFIG_ESP32P4_REV_MIN_301`) をそのまま使い、`CONFIG_ESP32P4_SELECTS_REV_LESS_V3` / `REV_MIN_100` は設定しない。
* `CONFIG_LDP_TEST_DEFAULTS` (既定は無効。実機確認用のブランチだけ `sdkconfig.defaults` で有効にする): 初期値に実機確認用のデータを入れる。キー12個 (K0〜K11、ノブとは連動しない) とノブ6個、下部ボタン8個のテスト用 config.json と、SD カードに `loupedeck/scripts/main.be` が無いときに書き込まれるテストスクリプト (既に `main.be` があれば、中身がこのテストスクリプトの以前のものでも上書きしない。最新のテストスクリプトにしたい時は `main.be` を消してから再起動する)。
  * キーに触れると緑になり、タッチ回数を表示する。
  * ノブは回すと値を一番近いキーに表示し、押すと 0 に戻る。
  * 下部ボタンは押すと LED の色が変わり、短く振動する。
  * すべてのイベントはスクリプトログ (`GET /api/scripts/log`) に出力される。
  * カードに config.json / main.be がある場合は効かない (全消去 `POST /api/storage/format` の後は適用される)。

## ビルド / 書き込み

```sh
git clone --recurse-submodules <repo>   # Berry は git submodule (既存クローンは: git submodule update --init --recursive)
. $IDF_PATH/export.sh          # ESP-IDF v6.0.1 以上
idf.py set-target esp32p4
idf.py build                   # 初回は managed components をレジストリから取得
idf.py -p /dev/ttyUSBx flash monitor
```

### 書き込み直した時に残るもの

設定は SD カードにあり、`idf.py flash` が書くのは内蔵フラッシュのブートローダー・パーティション表・アプリの領域だけなので、書き込み直しても変えた設定は残る。初期設定 (デモの画面) を書くのは、カードに `config.json` がない時、「既定に戻す」、全消去の時だけ。

| 場面 | 設定・アイコン・フォント・スクリプト・`ld.save` の値 (SD カード) | パスワード・API トークン・Spotify などの連携情報 (NVS) |
|---|---|---|
| `idf.py flash` で書き込み直す | 残る | 残る |
| `idf.py erase-flash`、`--erase-all` 付きの書き込み、`idf.py merge-bin` で 1 つにまとめた `.bin` (既定の raw 形式) の書き込み | 残る | **消える** (初回設定と連携のやり直しになる) |
| 新しいファームウェアで設定の形式が変わった | 残る。元のファイルを `config.json.format-番号` に控えてから、新しい形式に変換して使う | 残る |
| 古いリリースを書き込んだ | 残る。起動せず、キーに「新しいファームウェアを書き込んでください」と出る。新しいファームウェアを書き込めば元に戻る (下の「ファームウェアはアップグレードだけ」) | 残る |
| 設定が壊れていると判定される | 残る。初期設定で動くが `config.json` は変えず、控えを `config.json.bad` に残す。その間に保存、履歴からの復元、バックアップの読み込み、「既定に戻す」をした時だけ置き換わり、元の設定は「設定の履歴」(新しく保存する設定の `history` が 0 でなければ) と `config.json.bad` に残る。履歴の数の上限も新しく保存する設定の値 (初期設定では 10) になる。その間に作った「バックアップ」に入るのは初期設定 | 残る |
| 別の SD カードを挿す、カードを初期化する | そのカードには設定がないので初期設定になる (内蔵フラッシュに SD カードを使う前の設定があれば、それを写す)。元のカードを挿せば戻る | 残る |
| NVS に空きページがない | 残る | 残る。起動時に控えを取って書き直し、空きを作る。直せない時は消さずに読むだけにする (パスワード・トークン・連携の変更は、エラーを出して断り、元のままにする。Web UI の上に、保存できないことを出し続ける。起動のたびにもう一度直すことを試す) |

* ふだんの書き込みでは全消去をしない。必要な時は先に Web UI の「バックアップ」で連携情報も含めて保存しておく (パスワードと API トークンは入らないので、設定し直す)。
* 確認用のファームウェア (`CONFIG_LDP_TEST_DEFAULTS`) が作った `main.be` は、通常のファームウェアを書き込み直しても残って動く。要らなければ「本体の設定」の「スクリプト」で消す。
* `ld.save` の値は、どのファームウェアも同じ形式で読み書きするので残る (`script-data.json` が壊れている時の扱いは「保存先と config.json の保護」)。
* `ld.save` の値・パスワード・API トークン・連携情報の形式を変えるファームウェアを作る時は、元のデータを失わないようにしてから変換する処理を必ず付ける (REQ-0037)。アイコン・フォント・スクリプトは変えない。
* `partitions.csv` の `nvs`・`littlefs`・`nvs_keep` の位置は変えない (`scripts/check_flash_layout.py` が CI で検査する)。

### ファームウェアはアップグレードだけ

古いリリースへ戻すこと (ダウングレード) は認めない。戻せるようにすると、変えるたびに過去のリリースとの組み合わせを考えることになり、漏れがあれば設定が壊れるため (2026-12-26 の決定、REQ-0051)。

* **古いリリースを書き込むと**、設定やパスワードには触らずに起動を止め、キーに「新しいファームウェアを書き込んでください」と出す。Web UI は開けない。
* **直し方**: 前に動いていたものと同じか、それより新しいファームウェアを `idf.py flash` で書き込む。設定もパスワードもそのまま使える。`idf.py erase-flash` はしない。別の本体で使っていた SD カードを挿して止まった時は、元のカードに戻して電源を入れ直してもよい。
* **新しいリリースに不具合があった時**は、前に戻さず、直した新しいリリースを出す。
* 比べるのはリリースのタグからビルドしたものだけで、開発中のビルドはどの順番でも書き込める。ただし、`config.json` か NVS の形式が新しすぎる時は、開発中のビルドでも止まる。
* USB での書き込みそのものは止められない。この仕組みが入る前のファームウェアも止まらず、受け付けない設定を初期設定に置き換えることがある (元の設定は `config.json.bad` に残る)。

見分け方、決めた経緯、この仕組みの前のファームウェアの動きは [`docs/UPGRADE.md`](docs/UPGRADE.md)。

managed components (`idf_component.yml`): `espressif/cjson`, `espressif/mqtt`, `espressif/usb`, `espressif/ip101`, `espressif/usb_host_cdc_acm`, `espressif/mdns`, `espressif/esp_jpeg`, `joltwallet/littlefs`, `lvgl/lvgl`。版の固定は次の節。
パーティション (16MB): nvs / phy_init / factory 3MB / littlefs 4MB / nvs_keep 32KB (`partitions.csv`)。nvs_keep は NVS を直す間の控えで、ふだんは空。残りの約9MBは OTA 用に空けてある。littlefs は以前のファームウェアの設定を読み出すためだけに残している。

起動後、DHCP で IP を取得し、`http://loupedeck-standalone.local/` (mDNS) で Web UI にアクセスできる。

### 本体で IP アドレスを確かめる

**左端の丸ボタンを 10 秒押し続ける**と、離さなくてもキー上に IP アドレスとホスト名が出る (設定の内容によらない)。ボタンの普段の動作 (1 ページ目への切り替えとスクリプトの `on_button`) は、長押しの時も押した時に動く。キー・丸ボタン・ダイヤルのどれかを押すか、30 秒たつと元の表示に戻る。戻すために押した操作の割り当ては動かず、表示中はダイヤルを回しても何も起きない。

* IP アドレスがない時は、代わりに「IPアドレスを取得中です」「LANケーブルを挿してください」「有線LANを使えません」(Ethernet を初期化できなかった) のどれかが出る。状態が変われば表示も変わる。
* パスワードが未設定の間 (初回と、パスワードの初期化の後) は、長押ししなくてもセットアップコードの上下のキーに出る。その間、隠れているキー 0〜11 を押しても割り当ては動かない。
* 表示はそばにいる人にも見える。パスワードと API トークンは出さない。`brightness` が 0 でも、表示中は 6 の明るさになる。
* `POST /api/press` では開かない。SD カードがない時は Ethernet を起動しないので使えない。

> **ホスト名について**: mDNS / DHCP のホスト名は `idf.py menuconfig` → `Loupedeck-Standalone Ethernet` → `LDP_HOSTNAME` (既定 `loupedeck-standalone`) で決まる。カスタムのホスト名を使う場合や、古い `sdkconfig` (旧名称 `loupedeck-p4` など) を引き継いでビルドする場合は、**ビルド・書き込みの前に** `LDP_HOSTNAME` を確認/変更すること。`sdkconfig` に保存済みの値が優先されるため、既定値を変えても反映されず、上記 URL で接続できないことがある (その場合は `idf.py menuconfig` で直すか `sdkconfig` を削除して `idf.py set-target esp32p4` からやり直す)。

> **既存の `sdkconfig` について**: `sdkconfig.defaults` の値は、すでに `sdkconfig` に保存されている設定を上書きしない (ESP-IDF の仕様)。ESP-IDF や `sdkconfig.defaults` を更新した後に古い `sdkconfig` を使い回すと、新しい既定値が反映されないことがある。既存の `sdkconfig` があるチェックアウトでは、**ビルドの前に** `sdkconfig` を削除してから `idf.py set-target esp32p4` を実行すること (`LDP_HOSTNAME` などの手元の設定は `idf.py menuconfig` で入れ直す)。

## 構成

| ディレクトリ | 役割 |
|---|---|
| `main/` | `app_main`: NVS, event loop, 各コンポーネント初期化、イベント配線、UIタスク |
| `components/loupedeck/` | USBホスト + CDC-ACM、ハンドシェイク、0x82フレーミング、RX再構成、API、イベント |
| `components/netif_eth/` | 内蔵EMAC + IP101、DHCP、mDNS (`loupedeck-standalone`) |
| `components/nvskeep/` | 起動時に NVS を開く。空きページがない時に、パスワードや連携情報を消さずに直す。パスワードや連携情報を、書き込みが失敗しても電源が切れても、全部変えるか何も変えないように保存する |
| `components/ipscreen/` | 本体の画面での IP アドレスの確認: 左端の丸ボタンの長押しの判定と、キーごとの表示内容 |
| `components/storage/` | SD カード (SDMMC 4bit, FAT) のマウント (`/sd`)、電源断に耐えるファイルの置き換え、起動しない時のキー表示 (カードがない、ファームウェアが古い) |
| `components/upgrade/` | 古いリリースが書き込まれたことを見つける ([`docs/UPGRADE.md`](docs/UPGRADE.md)) |
| `components/config/` | `config.json` の読込・検証・保存、内蔵フラッシュからの引き継ぎ |
| `components/crashlog/` | 落ちた理由の記録: RTC メモリに手がかりを置き、次の起動で NVS と SD カードに残す |
| `components/actions/` | アクションレジストリ (`http`, `mqtt`, `wol`, `page`, `pc`) とワーカータスク |
| `components/auth/` | Web UI / API の認証 (パスワード、セッション、API トークン、物理リセット)。詳細は [`docs/AUTH.md`](docs/AUTH.md) |
| `components/pclink/` | PC エージェントとの接続: ペアリング、`pc` アクションの送信、エージェントからの表示の上書き (RAM のみ) |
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

## 設定 (SD カードの `loupedeck/config.json`)

```json
{
  "format": 1,
  "brightness": 6,
  "history": 10,
  "haptic": { "enabled": true, "strength": "short" },
  "active_page": 0,
  "saved_at": 1766366000,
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

* `format`: 設定の形式の番号。内容を変えて保存した時に機器が書く。番号のない設定 (2026-12-24 より前のファームウェアが書いたもの) は 1 とみなす。扱いは「保存先と config.json の保護」。
* `brightness`: 0..10。`history`: 残す設定の世代数 0..100 (既定 10)。`active_page` は起動時のページ (ページ切替は実行時のみで保存しない)。
* `saved_at`: この設定を保存した日時 (UNIX 秒)。保存した時に機器が書くので、PUT で送っても、手で書き換えても、次の保存で置き換わる。Web UI の保存ボタンの隣に「最後に保存: 2026/12/22 14:05:30」のように表示し、分からない時は「記録なし」と表示する。保存を押したブラウザの時計の時刻 (`X-LD-Time` ヘッダ) を使う。内容が変わらない保存では書き込まず、日時も変わらない。
* `haptic`: 押したときの振動 (省略可。**既定はオン**: `haptic` キー自体が無い場合や `enabled` を省略した場合もオン、`enabled: false` を明示したときだけオフ)。オンのとき、キーのタップ (タッチ開始)・ノブの押し込み・下のボタンを**押した瞬間**に振動する (離したとき・ノブの回転では鳴らない。キー外のタッチも対象外)。`strength` は `short`/`medium`/`long` (= `ld.vibrate` のパターン 1/10/15、既定 `short`)。保存後、次の操作からすぐ反映される。Web UI の「押したときの振動」チェックボックスと「強さ」で設定できる。
* キー `index`: 0..14 (機種によらず同じ範囲で検証する。Live が使うのは 0..11 で行優先 4x3、Live S は 0..14)。キーは**タップ(タッチ開始)**で `action` を実行。
* キーのラベル (`label`, UTF-8 で 47 バイトまで): `label_color` (`#RRGGBB`, 既定 `#FFFFFF`)、`label_size` (`small`/`medium`/`large` = Montserrat 14/20/28 px, 既定 `medium`)、`label_pos` (`top`/`center`/`bottom`, 既定 `center`)。本体の縁に隠れない範囲 (キーは 76x76) に収め、長いラベルは折り返す。名前の大きさは変えない。単語の間 (空白と改行) で折り返しても収まらない時は、単語の途中でも折り返し、それでも収まらない時は、最後の行の終わりを `...` にする (REQ-0056)。例えば `medium` の「Smart Home」は「Smart」と「Home」の 2 行に、「Speaker」は「Speak」と「er」の 2 行に出る。内蔵アイコンの下と、オン・オフを切り替えるキー (アイコンなし) には 2 行まで出る。アイコンがある場合は文字の背後に半透明の黒を敷く。
* **内蔵アイコン**: `icon` に `"builtin:<名前>"` (例 `"builtin:skip-back"`) を書くと、ファームウェアに入っている 85 個のアイコン ([Lucide](https://lucide.dev)、ISC / MIT、`components/render/icons/`) を表示する。SD カードにファイルは要らない。名前は Web UI のアイコンの一覧 (「内蔵アイコン」) で選べる。キーとダイヤル横の画面の両方で使える。
  * `icon_color` (`#RRGGBB`、省略時は `label_color`): アイコンの色。
  * キーではアイコンの下にラベルを 14px で出す。1 行に入らなければ、アイコンを上に寄せて 2 行にする (それでも入らなければ `...`)。`label_size` / `label_pos` は使わない。
  * このファームウェアにない名前は、設定を拒否せずにアイコンなしで表示する。
  * Spotify のキーとダイヤルは、操作の相手の機器がない間、灰色になって `No device` と出る ([docs/SPOTIFY.md](docs/SPOTIFY.md))。
  * `pc` アクションのキーとダイヤルは、PC エージェントとつながるまで灰色になる (内蔵アイコンのないキーは、名前の代わりに `NOT PAIRED` / `OFFLINE` と出る)。
* **オン・オフを切り替えるキー**: `"toggle": true` を書くと、今の状態をキーに出す。アイコンとラベルの大きさと位置は、ほかのキーと同じ (アイコンのないキーのラベルは、右上の点より下に置く)。オンは `icon_color` で塗りつぶし、オフは背景色のままで、どちらも右上に点が付く。状態が届いていない間は、塗らず、点も付けない。状態は次から届く。
  * アイコンもラベルもない Spotify の `shuffle` と `repeat` のキーは、`toggle` を書かなくても状態を出し、オンの色は Spotify の緑になる ([docs/SPOTIFY.md](docs/SPOTIFY.md))。
  * Spotify の `play_pause` (再生中がオン)、`shuffle`、`repeat` (1 曲だけ繰り返す間は、点の代わりに `1`)。最後に取得できた時から 30 秒以内に次の状態を取得できない (または、できる見込みがない) 時と、連携を解除した時は、状態が届いていない表示に戻る。
  * `pc` の `media` / `mute`: PC エージェントが知らせるミュートの状態。
  * それ以外 (照明など): スクリプトの `ld.key_state()`。スクリプトが渡した状態は、上の 2 つより優先し、次に渡すか、スクリプトを読み込み直すまで残る。元の機器と連絡が取れなくなった時は、スクリプトから `nil` を渡すこと。
  * 画像のアイコンを設定したキーには状態を出さない。
* ノブ `index` はハードウェアID: 1=TL, 2=CL, 3=BL, 4=TR, 5=CR, 6=BR。`cw`/`ccw` は回転、`press` は押し込み。
  * `repeat` (省略可): `"step"` (既定) = 1 回の回転イベントが複数コマ (`|delta|` > 1) のとき `cw`/`ccw` を**コマ数だけ繰り返し実行**する / `"once"` = イベントごとに 1 回だけ実行する。暴走防止のため 1 イベントあたり最大 10 回。`press` には影響しない。Berry の `on_knob(id, delta)` には常に実際の `delta` が渡る。
* `dial` (省略可、ノブ 1〜6): サービスの**ダイヤルモード**。`{"type":"service_dial","service":"spotify","modes":[{"mode":"volume","step":2},{"mode":"track"},{"mode":"playlist"}]}`。**回す = 現在のモードの操作**になり (モードは実行時のみ保持)、そのノブの `cw`/`ccw` は使われない。押し込みは、選んでいる候補に決める → (モードが 2 つ以上なら) 次のモード → (1 つだけなら) そのノブの `press` のアクション、の順に決まる。側画面にモード名と値が出る。詳細は [`docs/SERVICES.md`](docs/SERVICES.md)。
* **Web UI の画面**: 上の 3 つで切り替える。
  * **キーとノブ**: 本体と同じ形の絵と、割り当て。
  * **連携**: Spotify、パソコン、家の機器 (MQTT のつなぎ先)、ほかのアプリからの操作 (API トークンと、認証の要否)。
  * **本体の設定**: 画面と振動 (明るさ、振動、文字の書体)、ログイン (パスワード)、前の設定に戻す (設定の履歴)、バックアップ、最初の状態に戻す (既定に戻す、全消去)、スクリプト、落ちた記録。
  * 下の「本体に保存」は、どの画面でも見える。キーとノブ、明るさ、振動、MQTT のつなぎ先、履歴を残す数は、これを押した時だけ SD カードに書く。ほかの操作は、それぞれのボタンですぐに行う。
* **キーとノブへの割り当て** (REQ-0070, REQ-0071): 絵は本体と同じ形で、右に機能の一覧が出る。
  * **引いて置く**: 一覧の機能を、キーかノブへ引いて離す。置ける所は明るく、置けない所は理由と一緒に赤くなる。「回す機能」はノブに置く。「押す機能」をノブに置くと、ノブを押した時の機能になる。指では、少し押したままにすると引ける。
  * **押して選ぶ**: 絵の「＋」か、置きたい場所を押すと、そこに置ける機能だけが一覧に出るので、押して選ぶ。先に機能を押してから、置く場所を押してもよい。狭い画面では、絵の下に一覧が出る。
  * **動かす**: 置いたキーやノブを引くと、入れ替わる。ページの名前か丸ボタンの上で少し待つと、そのページが開く。「まとめて置く」で組み合わせを一度に置ける。「Spotify をまとめて動かす」で、並びのまま別の場所かページへ動かせる (REQ-0045)。
  * **選んだ場所の設定**: 絵の下に、「このキーを押すと」「このノブを回すと」「このノブを押すと」と、その機能に要る項目だけが出る。「試す」は、今の設定で本体から 1 回動かす (`POST /api/actions/test`)。文字、アイコン、色、画像は「見た目を変える」、文字の大きさや位置、オン・オフの表示、回す機能を 2 つ以上入れること、`repeat`、機能の種類と全部の項目 (JSON) は「くわしい設定」にある。画像は、キーは 90x90、ノブは 60x90 に縮めて本体に入れる。同じ名前の画像がもうある時は、後ろに番号を付けて別の画像として入れる。消すのは「本体の設定」の「画面と振動」。
  * **固定のプレイリスト** (REQ-0072): 「プレイリストを選ぶ」のノブの設定か、「連携」の「Spotify」で、共有リンクを貼って足す (ノブごとに 8 個まで)。ノブには、足したものだけが上から順に出る。全部外すと、自分のプレイリストが出る。
  * **保存**: 変えたものは、すぐ絵に出る。本体に書くのは、下の「本体に保存」を押した時だけ。保存していない変更の数を押すと中身が並び、「元に戻す」「やり直す」もできる。足りない項目があると、保存せずにその場所を開く。保存していない変更があるままページを閉じると、ブラウザが確かめる。
  * 絵の文字の大きさと折り返しは本体と同じ (内蔵フォントにない文字と、自分のフォントを登録している時は目安)。ジャケットや「NOT PAIRED」など、本体がその時の状態で出すものは出ない。本体が自分で描く所には「本体で表示」と出る。Live S (ノブの横の画面なし) では、ノブの文字と絵が出ないことを知らせる (`GET /api/state` の `loupedeck.side_screens`)。
  * サービスの機能は `GET /api/services` から出す。画面での名前、アイコン、本体に出す文字は `www/place.js` の `LOOK` にあり、無いものはファームウェアの名前で出る。
* **割り当てた機能の表示** (REQ-0054): 絵のキーとノブのすぐ下に、割り当てた機能の名前が出る (例: `次の曲`、`ページ: Music`、ノブは `右 次のページ` と `左 前のページ`。役割が 1 つの `dial` では、押した時の操作も出る)。サービスが 1 つだけの時は、サービスの名前を省く。割り当ての無い所には何も出ず、「＋」が付く。URL はホスト名だけ、MQTT はトピックだけで、送る中身と PC へ送る文字は出さない (同じトピックに別の値を送るキーや、ノブの右と左は、同じ文字になる)。
* **アクションの項目**: 選んだ機能に要る項目だけが出る。使うことの少ない項目 (http の待つ時間、mqtt の QoS と retain、wol の送り先など) は、値を入れてある時か、「くわしい設定」の「機能の種類と全部の項目を出す」にチェックした時に出る。
  * `http`: URL (`http://` か `https://`)、送り方 (GET/POST/PUT/PATCH/DELETE/HEAD)、body、headers、`timeout_ms` (最大 10000)。`mqtt`: topic (必須)、payload、qos (0〜2)、retain。`wol`: MAC アドレス、broadcast (省略可、IPv4)。`page`: 開くページか、前後への移動。`script`: `fn` (関数名)、`args` (最大 8 個)。`pc`: ショートカット (`+` で区切って 6 つまで)、文、開くもの、再生と音量、登録した操作。
  * JSON を直接書くこともできる。フォームと JSON は相互に変換され、フォームに無い項目は消えずに残る。JSON が不正な時と、フォームで扱えない形 (未知の `type` など) の時は、理由を出して JSON の表示のままになる。
  * 入力は、ファームウェアの検証と同じ規則で画面でも確かめる。最後の判定は本体がする。
  * 変換の関数は `www/index.html` と `www/place.js` の純粋関数で、`components/webui/test/` の Node のテストで確かめる (`scripts/host_tests_hardening.sh` から実行。node が無ければ飛ばす)。
* **ダイヤル横の画面** (Loupedeck Live / Razer Stream Controller。Live S には無い): メイン画面 (480x270) の左端 `x=0..59` と右端 `x=420..479` の列を、ノブ 1 つにつき **60x90** の枠 3 つに分けて使う。左列は上から ノブ 1 (TL)・2 (CL)・3 (BL)、右列は 4 (TR)・5 (CR)・6 (BR)。ノブのエントリに次の項目を足すだけで表示される (すべて省略可。**全部省略した枠は黒のまま**で、既存の設定はそのまま使える)。
  * `label` (UTF-8, 47 バイトまで), `icon` (`name.rgb565`), `bg` (`#RRGGBB`), `label_color` (文字色 `#RRGGBB`, 既定 `#FFFFFF`), `label_size` (`small`/`medium`/`large`, 既定は幅 60px に合わせて `small`), `label_pos` (`top`/`center`/`bottom`, 既定 `center`)。文字は縁に隠れない範囲 (46x74) に収め、折り返しと `...` の決まりはキーと同じ。キーと同じ検証・上限。
  * `icon` は **60x90 の RGB565 LE 生データ (10800 バイト)**。キー用 (16200 バイト) と同じアイコン置き場・同じ名前規則で、`POST /api/icons/{name}` はどちらのサイズも受け付ける。**ファイルサイズで用途を判別**し、サイズの合わないファイルは無視する (キー用アイコンを横画面に指定しても出ない)。
  * `icon` には内蔵アイコン (`"builtin:<名前>"`) も書ける。値がある時は、アイコン、大きな数字、バーを出し、ラベルは出さない (何の値かはアイコンで分かるため)。バーも `icon_color` で塗る。値がない時は、アイコンとラベルだけを出す。サービスのダイヤルでは、`icon` を書かなければ、モードを表す内蔵アイコンが出る。
  * `bar`: 値を表示するときの形 (`none` = 数字だけ / `horizontal` = 下に横バー (既定) / `vertical` = 右端に縦バー)。数字は 28px までの大きさで出す (`min` と `max` も入る大きさにそろえるので、回している間に大きさが変わるのは、小数が付いて幅が足りなくなる時と、範囲の端が 20px でも入らないほど広い時だけ)。内蔵アイコンがあれば、ラベルは出さない。なければ、ラベルを数字の上に出し (`medium` と `large` も 16px。名前の長さでは変わらない)、ラベルが 2 行の時は数字を小さくする。値そのものは Berry の `ld.knob_value()` で渡す (設定ファイルには書かない)。
  * ページを切り替えると、ダイヤル横の表示もそのページの内容に切り替わる。再描画は変化した枠だけ (キーと同じ署名方式)。
* **下の丸ボタン (8 個) はページ切替専用**: ボタン `i` (0..7) を押すと、ページ `i` (0 始まり) が存在すればそのページへ切り替える (`page` アクションと同じ実行時の切替で、保存しない)。ページが無いボタンを押しても何もしない (ログのみ)。9 ページ目以降には丸ボタンでは行けない (キーの `page` アクションで切り替える)。
  * 左端のボタン (0) は、10 秒押し続けると IP アドレスも表示する (「[本体で IP アドレスを確かめる](#本体で-ip-アドレスを確かめる)」)。
  * LED: ページが存在するボタンはそのページの色で点灯する。**アクティブなページのボタンは全輝度、それ以外は 25% に減光** (各チャンネル。点灯チャンネルは暗い色でも消えないよう最低 16 を保つ)。ページが無いボタンは**消灯** (`#000000`)。ページ切替・設定保存・スクリプト再読込・Loupedeck 再接続のたびに更新される。
  * ページの `button_color` (`#RRGGBB`, 省略可): そのページのボタンの色。省略時はページ番号ごとの固定パレット: 0=白 `#FFFFFF`, 1=赤 `#FF0000`, 2=緑 `#00C800`, 3=青 `#0064FF`, 4=黄 `#FFC800`, 5=紫 `#C800FF`, 6=シアン `#00C8C8`, 7=橙 `#FF6400`。Web UI のページ設定で色を選べる (8 個のボタンのプレビュー付き)。
  * 旧 `buttons[]` (`index`/`color`/`action`) は後方互換のため検証には通るが、**アクションも色も無視される**。Web UI では編集できない。
  * スクリプトの `ld.button_color(id, "#RRGGBB")` は実行時オーバーレイとして上に重なる (ページの有無に関係なくその色になる)。`on_button` イベントは従来どおりスクリプトにも届く。
* アクション `type`:
  * `http`: `{method, url, body?, headers?{}, timeout_ms?}` (https は証明書バンドルで検証)
  * `mqtt`: `{topic, payload?, qos?, retain?}` (ブローカーは `mqtt.uri`)
  * `wol`: `{mac, broadcast?}` (UDP 9)
  * `page`: `{page: <index|name>}` または `{delta: +1|-1}`
  * `pc`: ペアリングした PC エージェントへの操作。`{cmd:"hotkey", keys:[…]}` / `{cmd:"text", text}` / `{cmd:"launch", open}` / `{cmd:"media", action}` / `{cmd:"run", id}`。`target?` は相手の名前
  * `script`: `{fn, args?[]}` グローバル関数 `fn` を Berry で呼ぶ (下記「スクリプト」)
  * `service`: `{service, op, ...op のパラメータ}` 外部サービスの操作 (例 `{"type":"service","service":"spotify","op":"play_pause"}`)。op とパラメータはサービスのスキーマで検証される (`GET /api/services`)。下記「Spotify」/ [`docs/SERVICES.md`](docs/SERVICES.md)

## スクリプト (Berry)

[Berry](https://github.com/berry-lang/berry) (upstream master `9f6fbc9`, git submodule `components/berry/berry`。v1.1.0 は `json.load` のスタック確保バグ (深いネストでヒープ破壊) を含み、修正を含む tag がまだ無いため master の特定コミットに固定) を組み込み、ノブ・ボタン・タッチ・HTTP の結果に応じた処理やキー表示の更新を書ける。
Web UI の「本体の設定」の「スクリプト」 (または `PUT /api/scripts/main.be`) で編集し、`POST /api/scripts/reload` (UI の「保存して再読込」) で反映する。起動時に `loupedeck/scripts/main.be` があれば自動で読み込む。

### 仕組みと制約

* Berry VM は**専用タスク `script` だけ**が触る。USB/イベントループ側は `xQueueSend(…, 0)` でイベントを積むだけでブロックしない (キュー満杯時は破棄しログに警告)。スクリプト側に該当ハンドラが無いイベントは積みもしない。
* VM のヒープは **PSRAM のみ** (`script_alloc.c`: 内部 RAM へのフォールバックなし) で、上限付きカウントアロケータ経由。上限は menuconfig `LDP_SCRIPT_HEAP_MAX_KB` (既定 2048KB)。超えると Berry が `memory_error` を投げる (スクリプトが `var` でグローバルに溜め込んだ分は reload まで解放されない)。上限の手前に GC 用の余裕 (上限/32) を残す。
* ファイル/OS/`sys`/共有ライブラリ/バイトコード読み書きは**無効** (`berry_conf.h`)。ファイルは `ld.include("name")` (= `loupedeck/scripts/name.be`) だけ。使えるモジュール: `string json math time global gc introspect strict` と `ld` `net` `spotify` (`import` 不要でグローバルとしても見える)。
* **暴走対策 (協調停止。タスクの kill はしない)**:
  1. VM のハートビート (約 16k 命令ごと、命令の境界でのみ実行) が実時間を見て、1 ハンドラあたり `LDP_SCRIPT_BUDGET_MS` (既定 3000ms) を超えると `timeout_error` を投げる (`net.http` 等の待ち時間は数えない)。期限を過ぎている間は**ハートビートのたびに**再度投げる。
  2. `try/except` で握り潰して回り続けても、期限から 500ms 後には VM が最上位の保護呼び出しへ `longjmp` で強制的に戻り、**VM を破棄**する (スクリプトの状態は失われ、`main.be` を自動で再読込。2 回連続、または `main.be` の読み込み中に起きた場合は再読込せずセーフモードへ)。ネイティブ関数の途中では止まらない (命令境界のみ) ので、ロック保持中に止まることはない。
  3. それでもハンドラが戻らない場合 (ネイティブ呼び出しで固まる等) のみ、監視タイマーが `esp_restart()` する (ログに理由を残し、次の起動はセーフモード)。`net.http` 中は猶予を 60 秒に延ばす。
  VM を触るのは `script` タスクだけ (監視タイマーは VM に触らない)。
* **スタック/再帰対策**: `script` タスクのスタックは 32KB 以上 (menuconfig `LDP_SCRIPT_TASK_STACK`, 既定/下限 32768)。Berry は `tostring`/JSON/比較などで C 再帰するため、(a) `ld.include` のネストは 4 段まで (`include_error`)、(b) アロケータがタスクスタックの残りを見張り、残り 8KB を切ると確保に失敗させて Berry の `memory_error` に変換する (巨大にネストしたデータの `str()`、`tostring()` の自己再帰など。再帰の各段で確保が起きることを利用)。確保を伴わない再帰 (ネストしたリストの `==` / `!=`) は、Berry の `be_assert` (`berry_conf.h` で `BE_DEBUG=1` にして有効化) に仕込んだスタック検査で同じ `memory_error` にする。`json.dump` は事前に値の木を走査して **ネスト 32 段超 (循環を含む)・走査 8192 値超・list/map 以外のインスタンス (ユーザー定義 `tostring` がダンプ中に走るため) を `value_error` で拒否**する、(c) Berry の値スタックは `BE_STACK_TOTAL_MAX`、構文解析は `BE_MAX_PARSER_DEPTH`=25 で制限。`json.load` も文字列を事前走査して **ネスト 32 段超を `value_error` で拒否**する (HTTP 応答など外部入力の保護。Berry 本体側の修正も取り込み済み)。
* **セーフモード**: 前回の起動が **panic / ウォッチドッグ (`esp_reset_reason`) でスクリプト実行中に落ちた**場合、または上記の強制停止が繰り返された場合、`main.be` は自動では読み込まれない (RTC_NOINIT の実行中フラグ + NVS に永続化)。Web UI/API は先に起動するので、`main.be` を直すか消して `POST /api/scripts/reload` (ユーザー操作の reload はセーフモードを解除して実行する。再び落ちれば次の起動で再度セーフモード) するか、`POST /api/scripts/safe_mode/clear` で解除する。状態は `GET /api/scripts/log` の `safe_mode` で見える。起動順は Web UI → `ld_init()` → スクリプト読み込み。NVS への保存に失敗した場合 (監視タイマーによる再起動の直前など) は RTC メモリのマーカーが再起動後の起動をセーフモードにする (電源断では消える)。`safe_mode/clear` は NVS に保存できなかったら 500 を返し、セーフモードのまま残る。
* **ヒープ破棄時のデストラクタ**: VM の破棄 (reload/強制停止) では、スクリプトが定義した `deinit` は**呼ばない** (呼ぶと、そこで無限ループ/例外されたときにファームが止まるため)。
* `net.http` は `script` タスク上で同期実行。`timeout_ms` (既定 5s, 最大 15s) は**リクエスト全体**の期限 (DNS・接続・TLS・送信・ヘッダ・本文を含む)。ESP-IDF の `esp_http_client_read()` は内部で recv を繰り返すため、1 バイトずつ少しずつ送るサーバーだと 1 回の呼び出しが期限を超えて続く。そのためリクエストは使い捨ての補助タスク (`script_http`, スタック 12KB) で実行し、`script` タスクは期限で待つのをやめて `status 0` + `"error":"timeout"` を返す (補助タスクは小さな読み取り単位ごとに中止フラグを見て自分で終了し、接続と確保した領域を解放する。期限後に残るのは最大 1 回の読み取り (64 バイト分の recv。ブロック中の recv は IDF 6.0.1 には `esp_http_client_get_socket()` があるが現状は使っておらず中断しないので、その recv の自身のタイムアウトまで生きる) だけ。同時に存在する補助タスクは 2 つまでで、超えると `net.http` は即座に `"error":"busy"` を返す。期限を過ぎてから完了した結果は成功として返さず `timeout` にする)。ホスト環境では実行できず、ファームウェアのビルドでのみ検証している。**実行中は他のイベントが待たされる** (キューに積まれる)。アクションワーカーは経由しないのでデッドロックしない。レスポンスボディは先頭 16KB まで (超過分は切り捨て、エラーではない)。接続/ヘッダ/本文受信の失敗・Content-Length に満たない切断・期限切れ・メモリ不足は `status == 0` と `"error"` で返る (404 などの正常な応答は通常どおり `status` で返る)。
* **ラベル/背景色/ボタン色/明るさの上書きはオーバーレイ**: 設定 (`config.json`) の上に実行時だけ重ね、**保存しない**。再起動、`reload` (オーバーレイ全消去) で消える。Web UI で設定を保存しても維持される。キーの上書きはページ番号ごと (省略時は呼んだ時点のアクティブページ)、ボタン色と明るさは全ページ共通。設定にないキーにも表示できる。
* **ダイヤル横の画面の上書き** (`ld.knob_label` / `ld.knob_value`) もキーと同じオーバーレイで、**保存しない** (残したい値は `ld.save` で残し、`main.be` で表示し直す)。ページ番号ごとに持つので、ページを切り替えるとそのページの上書きが表示される。
* `ld.label` 等で変更すると、**ハンドラ終了時に 1 回**自動で再描画を要求する (描画は既存の署名方式: 変化したキーだけ)。`ld.redraw()` はその場で要求する。要求がイベントキュー満杯で届かなかった場合は「再描画待ち」を保持し、`script` タスクが約 200ms ごとに再試行する。
* 設定済みのアクション (`http` 等) とスクリプトのイベントは**両方**実行される (スクリプトは設定アクションを抑止しない)。

### API リファレンス

`ld` (デバイス)

| 関数 | 説明 |
|---|---|
| `ld.label(key, text [, page])` | キーのラベルを上書き (UTF-8, 47 バイト)。`text` は文字列/数値/bool、`nil`/`""` で空表示 |
| `ld.bg(key, "#RRGGBB" [, page])` | キーの背景色を上書き |
| `ld.key_state(key, on [, text [, page]])` | オン・オフを切り替えるキーの状態。`on` は `true` / `false` / `nil` (分からない)。`text` (15 バイトまで) は、半角 2 文字までなら、オンかオフの間、右上の点の代わりに出る。それより長い文字は出ない |
| `ld.knob_label(knob, text [, opts])` | ダイヤル横の画面 (ノブ `knob` = 1..6) のラベルを上書き。`opts` は map: `fg` / `bg` (`"#RRGGBB"`), `icon` (`"name.rgb565"` か `"builtin:<名前>"`, `""` で解除), `page` (ページ番号、省略時はアクティブページ)。`opts` に未知のキーを書くと `value_error`。`text`: `nil` は**ラベルを変更しない** (設定のラベルのまま色やアイコンだけ変えられる)、`""` で空表示。47 バイトを超える `text` は反映せず `false` を返す (`ld.label` のように切り詰めない)。値表示中のラベルは、内蔵アイコンがあれば出ず、無ければ 1 行 (長いと `...` で省略)・最大 medium で描く |
| `ld.knob_value(knob, value, min, max [, page])` | ダイヤル横の画面に値 (数字 + `bar` の形のバー) を表示。`value` は整数/実数で、`min`〜`max` の範囲に収めてバーの長さを決める (範囲外は端に張り付く)。`max > min` でなければ `false`。整数値は `42`、小数は `0.5` のように表示。数字が枠に収まらない桁数のときは小さくし、それでも収まらなければ `12.3k` / `1.2M` のような短縮表記にする (`|値| >= 1e9` は `--`)。**値の表示を消すにはスクリプトの `reload` (オーバーレイ全消去) が必要** (設定の保存・再読込では消えない) |
| `ld.redraw([key])` | 再描画を要求 (変化したキーのみ描画される) |
| `ld.button_color(id, "#RRGGBB")` | 丸ボタン (0..7) の LED 色 |
| `ld.vibrate(pattern)` | バイブ (`1` 短, `10` 中, `15` 長) |
| `ld.page(index_or_name)` | ページ切替 (実行時のみ) |
| `ld.brightness(0..10)` | 明るさ |
| `ld.log(msg)` / `print(...)` | ログ (`GET /api/scripts/log`) |
| `ld.tick(ms)` | `on_tick` の周期 (0 で停止, 最小 100)。既定は menuconfig `LDP_SCRIPT_TICK_MS` (1000) |
| `ld.millis()` | 起動からの ms |
| `ld.include("name")` | `loupedeck/scripts/name.be` を読み込んで実行 |
| `ld.save(name, value)` | 値を残す。再起動しても `reload` しても消えない。`value` は bool/数値/文字列/list/map (`json.dump` できるもの)、`nil` で削除 |
| `ld.load(name [, default])` | `ld.save` した値。無ければ `default` (省略時は `nil`) |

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

`ld.save` の名前は英数字と `_` `.` `-` で 32 文字まで、全ての名前と値の合計は 32KB まで (超えると `value_error`)。メモリが足りない時は `ld.save` も `ld.load` も `memory_error` になる (`default` は返さない)。値は JSON で残すため、**小数は有効 6 桁に丸められ** (`3.0` は整数の `3` になる)、map のキーは文字列になる。桁が要る値は整数か文字列にする。書き込むのは `ld.save` で値が変わった時だけで、続けて呼んだ分は 2 秒以内にまとめて書く (直後に電源を切ると、最後の変更は残らない)。カードに書けない時はログにエラーを出し、約 30 秒ごとにやり直す。全消去 (`/api/storage/format`) をすると、動いているスクリプトの `ld.save` は、次に読み込み直すまで `io_error` になる (変数に残った古い値を書き戻さないため)。`on_tick` などで変わり続ける値を保存すると、2 秒ごとの書き込みになってカードの寿命を縮めるので、残したい時だけ呼ぶ。

```berry
var count = ld.load('count', 0)
def on_button(id, pressed)
  if id == 1 && pressed
    count += 1
    ld.save('count', count)
    ld.label(0, count)
  end
end
```

引数は呼び出しごとに検証される: **個数が合わない・型が違うと `type_error`** (使い方がメッセージに入る。以前のように古いスタック値を読むことはない)、値の範囲外 (色が `#RRGGBB` でない、`qos` が 0..2 でない、整数が 32bit 外) は `value_error`。例外はログに出る。戻り値の `bool` は成功/失敗。

イベントハンドラ (定義した関数だけ呼ばれる)

| 関数 | 呼ばれるとき |
|---|---|
| `on_button(id, pressed)` | 丸ボタン `id` 0..7 の押下/離上。左端 (`id` 0) は 10 秒押し続けると IP アドレスも表示する。その画面を閉じるために押した時は、どのボタンも届かない |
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

Web UI の「本体の設定」の「バックアップ」で、キー設定・全スクリプト・全アイコンを 1 つの JSON ファイルに保存 (「バックアップ」)・復元 (「読み込み」) できる。「最初の状態に戻す」の「既定に戻す」はキー設定だけをファームウェアの初期設定に戻す (確認あり。戻す前の設定は履歴に残る)。初期設定は、内蔵アイコンを付けた 4 ページの例 (Home / Music / PC / House、`components/config/default_config.h`)。設定ファイルのない SD カードで起動した時にも入る。使える設定がカードにある時は変えない。「最初の状態に戻す」の「全消去」は、カードにあるこの機器の設定とデータを全て消して初期設定に戻す (「全消去」と入力するまで押せない。消えるものと残るものは画面に出る)。カードを使わなくなった時の手順は「[SD カードを使わなくなったら](#sd-カードを使わなくなったら)」。Spotify のキーは連携した後、PC のキー (macOS のショートカット) は PC エージェントとつないだ後に動く。照明などの MQTT のキーと Wake PC は、見本の値が入っているだけなので、ブローカーと MAC アドレスを自分のものに書き換えるまで役に立たない。MQTT のキーのオン・オフは、スクリプトから `ld.key_state()` で状態を渡すまで `--` のまま。ラベル用フォント、ログインパスワード、セッション、API トークンは含まれない (ほかに入らないものは docs/BACKUP.md)。

* 連携情報 (Client ID・refresh token。登録済みの全サービス) は**選んだときだけ**含める。含める場合は「パスフレーズで暗号化」(推奨、PBKDF2-HMAC-SHA256 10 万回 + AES-256-GCM。**本体で**暗号化する: Web UI は HTTP 配信でブラウザの `crypto.subtle` が使えないため) か、警告付きで平文かを選ぶ。含めなければ、復元後に「連携」タブで再認可する。
* 復元は先に全体を検査 (ファイルの形式・名前・サイズ、キー設定の検証、連携情報の復号) し、1 つでも不正なら何も書き込まない。通れば確認ダイアログ (削除されるスクリプト・アイコン名を表示) のあと、アイコン→スクリプト→連携情報→キー設定の順に書き込み、最後にファイルに無い本体のスクリプト・アイコンを削除して、結果を項目ごとに表示する。**読み込みはファイルの内容での置き換え**で、スクリプトとアイコンは元に戻せない (前のキー設定は履歴に残る)。ファイルに連携情報が無ければ本体の連携情報は変更せず、フォントも変更しない。テスト用ファームはバックアップに `main.be` が無いと再読込時に作り直す (docs/BACKUP.md)。
* 形式、暗号化の仕様、セキュリティ上の注意は [`docs/BACKUP.md`](docs/BACKUP.md)。

## ラベル描画と日本語フォント

ラベルは LVGL v9 でオフスクリーン描画する (表示ドライバなし。90x90 の RGB565 バッファに FULL モードで描画し、そのまま `ld_draw_key()` へ渡す。LVGL の RGB565 はメモリ上リトルエンディアンで、スワップ不要)。
LVGL は UI タスクからのみ、内部ミューテックス越しに同期的に呼ぶ (USB コールバックからは呼ばない)。LVGL のタイマ/タスクは使わず `lv_refr_now()` を直接呼ぶ。
再描画は**変更のあったキーだけ**: キーごとに (背景/アイコン名/ラベル/色/サイズ/位置) の署名を持ち、一致すれば描画も USB 転送もしない。再接続、アイコン・フォントの更新時は全キーを再描画する。

文字の大きさと折り返しは `rt_fit()` (`components/render/render_text.c`) が決める。まず単語の間で折り返す。日本語は空白で区切らないので、1 行に収まらない時は文字の間で折り返す (`、` `。` `ー` や小さい仮名は行の先頭に置かない)。名前 (自分で付けたラベル、Spotify などのサービスから届く曲・プレイリスト・再生先の名前) の大きさは変えない。1 行に入らない単語は途中で折り返し (1 行に 3 文字以上入る幅なら、最後の 1 文字だけを次の行に残さない)、それで全部が収まらなければ、どの単語も途中で折り返してみて (全部を出すほかの方法が無い時だけ、`、` や `ー` も行の先頭に来る)、それでも収まらない時だけ、最後の行の終わりを `...` にする。操作している間 (キーに触れるか、ノブを回すか押してから、名前が末尾まで 1 回出るまで) は、収まらない名前を横に流して全部を見せる。今の曲の名前は、出ている間ずっと流す (`docs/SERVICES.md` の「長い名前を流す」)。行の間隔は、アップロードしたフォントが広い行を求めても、文字の大きさ + 2px に詰める (日本語のフォントでも、内蔵フォントと同じ行数が入る)。ジャケットを出すキーと、ジャケットを見ながらノブで選んでいる間の名前は、ジャケットの大きさを優先して 1 行にする。本体が出す案内 (IP アドレス、「NOT PAIRED」など) と、時間などの短い文字と、オン・オフのキーの右上の印は、単語の途中では折り返さず、10px まで小さくして全部を出す。ダイヤル横の画面では、サービスの「1:23/3:45」のような文字と、内蔵アイコンの下の文字を、1 行に入らなければ `/` の後でも折り返す。

内蔵フォント (Montserrat 10/12/14/16/18/20/28) は **ASCII のみ**。日本語を表示するには TTF をアップロードする:

```sh
# 例: M PLUS 1p / Noto Sans JP を使う文字だけにサブセット化 (pyftsubset)
pyftsubset NotoSansJP-Regular.ttf --text-file=used_chars.txt --output-file=label.ttf
curl -X POST -H 'X-LD-Request: 1' --data-binary @label.ttf http://loupedeck-standalone.local/api/fonts/label.ttf
curl -X DELETE -H 'X-LD-Request: 1' http://loupedeck-standalone.local/api/fonts/label.ttf   # 内蔵フォントに戻す
```

Web UI の「本体の設定」の「画面と振動」からもアップロード/削除できる。`loupedeck/fonts/label.ttf` が存在すればそれを (LVGL tiny_ttf で、14/20/28px と、本体の案内などを収めるのに要る時だけ 10/12/16/18px も) 使い、無ければ内蔵フォントを使う。TTF に無い文字は内蔵 Montserrat にフォールバックする。

* **メモリ**: TTF ファイル全体を PSRAM に読み込んで保持する (tiny_ttf はデータポインタを直接参照する)。さらにグリフキャッシュが、使ったサイズの分 (3〜7) PSRAM に確保される。フル版の Noto Sans JP (数MB) は上限 (3MB) を超えるので、使う文字のサブセットを作ること (数十〜数百KB が目安)。アップロードには SD カードにファイルの 3 倍＋64KB の空きが必要 (途中で失敗しても今のフォントを失わないように、写しを作ってから置き換えるため)。
* **対応フォーマット**: TrueType アウトライン (`glyf`+`loca`) の `.ttf` のみ。OpenType-CFF (`OTTO` / `CFF ` / `CFF2`) は拒否される。cmap は Unicode サブテーブル (format 0/4/6/12) が必要。カーニングは、内蔵フォントと同じく無効化している。
* **アップロード時の検証** (サイズ 1KB〜3MB → `render_ttf_check` → 描画と同じローダ (LVGL tiny_ttf) での試行パース。通らなければ 400): stb_truetype が参照するオフセット (sfnt テーブルディレクトリ、cmap の全エンコードレコードと選択サブテーブルの内部カウント・glyphIdArray の到達範囲・参照グリフ ID < numGlyphs、maxp、head の indexToLocFormat、loca の長さ・単調性・glyf 長以内、hhea/hmtx の長さ) がすべて範囲内かを確認し、不正なら拒否する。使わないカーニングの表 (`GPOS` と `kern`) は、メモリに読み込んだ写しから外してから LVGL に渡す (カード上のファイルは変えない)。
* **残存リスク**: 検証は `glyf` 内の個々のグリフデータ (輪郭点数・フラグ・座標) までは解析しない。stb_truetype は悪意あるフォントを想定した設計ではないため、描画時の範囲外読み出しを完全には防げない。**信頼できるフォントだけをアップロードすること** (Web UI/API は LAN 内利用前提)。
* フォントのアップロード/削除後は自動で全キーを再描画する。

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/` | Web UI (単一HTML埋め込み。認証不要) |
| GET | `/api/health`, `/api/auth/status` | 認証不要。`{"ok":true}` / `{state,authenticated,via,api_auth_required}` |
| POST | `/api/auth/setup`, `/api/auth/login`, `/api/auth/logout` | 初回パスワード設定 (未設定の間だけ。ボディ `{"password","code"}`、`code` は本体画面の 6 桁) / ログイン `{"password"}` / ログアウト (セッション Cookie) |
| POST | `/api/auth/password` | `{"current","new"}`。要ログイン (トークン不可)。全セッション破棄 |
| PUT | `/api/auth/settings` | `{"api_auth_required":bool}`。`false` で `GET /api/state` と `POST /api/press` だけ認証なしで使えるようにする (既定は `true`)。要ログイン (トークン不可) |
| GET / POST / DELETE | `/api/auth/tokens`, `/api/auth/tokens/{id}` | API トークンの一覧 / 発行 `{"name"}` (トークンは応答に 1 回だけ) / 無効化。要ログイン (トークン不可) |
| GET / PUT | `/api/config` | 設定の取得 / 検証して保存 (不正なら 400 + `{"error"}`、以前のフラッシュの設定をまだ引き継げていない時は 409)。保存後に画面を再描画。保存の応答は `{"ok":true,"history":true,"changed":true,"saved_at":1766366000}` で、内容が同じで書き込まなかった時は `changed` が `false`、カードの空きが足りず前の設定を履歴に残せなかった時は `history` が `false` |
| POST | `/api/config/validate` | 設定 JSON の検証だけ (`PUT` の予行。保存しない)。`{"ok":true}` または 400 `{"error"}` (メモリ不足で検証できない時は 503) |
| POST | `/api/config/prepare` | 設定を置き換える前の準備だけをする (今の `config.json` を控える必要があれば控える。設定は変えない)。`{"ok":true}`、または保存を断る時と同じ 409。復元で、ほかのものを書く前に使う |
| POST | `/api/config/reset` | ボディ `{"confirm":"RESET"}` 必須。キー設定を初期設定に戻す。戻す前の設定は履歴に残り、`history` の値は変わらない。応答と 409 は `PUT /api/config` と同じ (アイコン・スクリプト・フォント・連携・パスワードは変わらない) |
| GET | `/api/config/history` | 以前の設定の一覧 (新しい順)。`[{"id":12,"time":1766366000}]`。`time` は保存日時 (UNIX 秒、不明なら 0) |
| GET | `/api/config/history/{id}` | その世代の設定 |
| POST | `/api/config/history/{id}/restore` | その世代の設定に戻す。戻す前の設定は履歴に残る。`history` の値は変わらない |
| POST | `/api/backup/secrets` | 連携情報のバックアップ用。`{"encrypt":false}` または `{"encrypt":true,"passphrase":"..."}` (8〜128 バイト)。平文、または PBKDF2-HMAC-SHA256 + AES-256-GCM の封筒を返す (`docs/BACKUP.md`) |
| POST | `/api/backup/secrets/import` | `{"secrets":{...},"passphrase":"...","dry_run":bool}`。連携情報の検査 / 復元。サービスごとの結果 `results[]` を返す。パスフレーズ違い・改ざんは 400 |
| GET | `/api/crashes` | 落ちた記録の要点。直近 4 件、新しい順 |
| GET | `/api/crashes/{id}` | 記録の全文 (text/plain)。カードになければ NVS の要点だけを返す。どちらにもなければ 404 |
| GET | `/api/state` | `authenticated`, IP, Loupedeck 接続状態/モデル/FW, ページ, 設定を保存した日時 `saved_at` (不明なら 0), ヒープ, `storage`, `nvs` (下記)。認証なしで応えた時は、Loupedeck のシリアル番号と `storage.note`・`nvs` を含まない |
| GET | `/api/icons` | アイコン一覧 `[{name,size}]` (`size` が 16200 ならキー用、10800 なら横画面用。Web UI のキー用アイコン選択は 16200 のものだけを出す) |
| GET / POST / DELETE | `/api/icons/{name}` | アイコン取得 / 登録 (ボディは RGB565 LE の生データで、**16200 バイト** (90x90 キー用) か **10800 バイト** (60x90 横画面用)。用途はサイズで決まる) / 削除 |
| GET | `/api/pc` | PC エージェントとの接続状態 (`state`, `paired`, 相手の名前とアドレス, ペアリングの進み具合など。トークンは返さない)。カードの記録を読めない時と、起動時の自己診断か初期化に失敗した時 (`state` が `disabled`) は、`warning` に出る |
| GET | `/api/pc/discover` | LAN 内の PC エージェントを mDNS で探す |
| POST / DELETE | `/api/pc/pair` / `/api/pc` | ペアリング開始 `{"code","host"?,"port"?,"agent_id"?}` (202。結果は `GET /api/pc`、ペアリング済みなら 409) / 解除。要ログイン (トークン不可)。解除したことを NVS に記録できなかった時は `{"ok":true,"warning":"…"}`、カードの記録を消せなかった時は 500。どちらも、再起動か新しいペアリングまで `GET /api/pc` の `warning` にも出る |
| GET / POST / DELETE | `/api/fonts/label.ttf` | ラベル用フォントの状態 / 登録 (ボディは TTF 生データ, 1KB〜3MB) / 削除。変更後は全キー再描画 |
| GET | `/api/scripts` | スクリプト一覧 `[{name,size}]` |
| GET / PUT / DELETE | `/api/scripts/{name}.be` | スクリプト取得 (text/plain) / 保存 (ボディはソース, 32KB まで) / 削除 |
| POST | `/api/scripts/reload` | VM を作り直して `main.be` を再実行。`{"ok":true}` または `{"ok":false,"error":"..."}` |
| POST | `/api/scripts/safe_mode/clear` | セーフモードを解除 (次の reload/起動で `main.be` を読む)。`{"ok":true}` |
| GET | `/api/scripts/log?since=N` | 直近の print/エラー (リングバッファ 64 行。RAM だけに持ち、再起動で消える) `{"next":N,"safe_mode":bool,"lines":[{seq,t,msg}]}`。`since` が最新より大きい (再起動した) 場合は最古の行から返す |
| POST | `/api/actions/test` | `{"action":{...}}` を検証し、アクションワーカー上で実行して結果を返す (最大 11 秒待つ。超えたら 504。アクション自体は裏で続行)。`script` タイプはスクリプトタスクでの関数の実行結果を待ち、関数が未定義・例外・強制停止なら 502 とその理由を返す |
| POST | `/api/press` | `{"key":0〜14}` か `{"button":0〜7}`。本体でそのキー・丸ボタンを押した時と同じ動作 (今のページの割り当てとスクリプトのフック) を実行する。`{"ok":true}` は受け付けたことだけを示し、動作の結果は返さない |
| GET | `/api/services` | サービスのスキーマ (op・モード・パラメータ) と状態 `status:{linked, client_id_set, client_id, auth_pending, last_error}` (トークン類は返さない) |
| POST | `/api/services/<id>/client` | `{"client_id":"..."}` を NVS に保存 (変更すると連携解除) |
| POST | `/api/services/<id>/auth/start` | 認可 URL `{"url":"..."}` を返す |
| POST | `/api/services/<id>/auth/finish` | `{"input":"<貼り付けた URL または code>"}` でトークン交換 (最大 14 秒待つ) |
| POST | `/api/services/<id>/unlink` | 連携解除 (refresh token を消す) |
| POST | `/api/storage/format` | SD カードの `loupedeck/` フォルダを消して初期設定で作り直す。要ログイン (トークン不可)。ボディ `{"confirm":"FORMAT"}` 必須。設定とその履歴・アイコン・フォント・スクリプトとそのデータ・落ちた記録・PC エージェントとのペアリングが全て消える。NVS にあるもの (パスワードと API トークン、外部サービスの連携、落ちた記録の要点) は残る。PC 連携を解除したことを NVS に記録できなかった時は `{"ok":true,"warning":"…"}` |

アイコン名は `[A-Za-z0-9_-]{1,32}.rgb565` (`{name}` に拡張子が無ければ自動付与)。Web UI はブラウザ上で画像を 90x90 の RGB565 LE に変換してアップロードする。
**認証 (#14, #21)**: `/` と画面の部品 (`/place.js`・`/drag.js`・`/icons.js`・`/label.woff2`)・`/api/health`・`/api/auth/status`・ログイン系以外は**すべて認証必須** (読み取りの GET も)。状態の確認 (`GET /api/state`) とボタン操作 (`POST /api/press`) の 2 つだけは、「連携」の「ほかのアプリからの操作」でオフにできる (既定は必須)。ブラウザは Web UI でパスワードログイン (初回は設定画面で、Loupedeck の画面に出る 6 桁のコードが必要。パスワードは 12 文字以上、半角英数字と記号のみ)、スクリプトや PC アプリは「連携」の「ほかのアプリからの操作」で名前付きトークンを発行して `Authorization: Bearer <token>` で呼ぶ。仕様・保存形式・パスワードを忘れたときの物理リセット手順は [docs/AUTH.md](docs/AUTH.md)。通信は当面 HTTP (LAN 内前提) なので、盗聴され得ることには変わりない。スクリプトに書いた外部サービスのトークンは、API にログインできる人だけが読める。

```sh
curl -H 'Authorization: Bearer ldt_...' http://loupedeck-standalone.local/api/config
# 「API の認証」をオフにした時 (トークンなし。X-LD-Request は必要)
curl -X POST -H 'X-LD-Request: 1' -d '{"key":0}' http://loupedeck-standalone.local/api/press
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

* 設定の大きさは 32KB まで。ファームウェアが自分で決める項目 (`format`、`saved_at`、履歴から戻す時に今の値を引き継ぐ `history`) は数えない (数えると、一度受け付けた設定が、保存し直しやバックアップからの復元で断られることがある)。
* JSON ボディ (`/api/config`, `/api/actions/test`, `/api/storage/format`) と起動時に読む `config.json` は、パース前に括弧のネスト深さを反復的に走査し、**16 段を超えると 400** (深いネストによる httpd スタック枯渇対策)。文字列内の括弧は数えない。httpd タスクのスタックは 16KB。
* ボディ受信は、無通信 (10 秒) が連続 3 回、またはボディ全体が 30 秒 (フォントは 120 秒) を超えると中断し `408 Request Timeout` + `Connection: close` を返す。1 本の低速/無言の接続が httpd (単一ワーカー) を占有し続けることはない。
* http アクションの `timeout_ms` は最大 10000 (10 秒) に丸める (未指定は 5000)。

### 保存先と config.json の保護

設定・アイコン・スクリプトなどのデータは全て SD カードの `loupedeck/` フォルダに置く。内蔵フラッシュ (NVS) に置くのは次のものだけで、どれも書くのはまれなので、フラッシュの劣化は避けられる。

* スクリプトのセーフモードの印と、落ちた理由の要点 (落ちた時と解除した時だけ書く)
* これまでに動いた最も新しいリリースの番号 (新しいリリースが初めて起動した時に 1 回だけ書く)。古いリリースを動かさないため。
* PC エージェントとのペアリングを解除した印 (最初の解除か全消去の時に 1 回だけ書く)。別のカードを挿した時に、以前のファームウェアのペアリングが戻らないようにする
* SD カードに残すジャケットの画像を読むための鍵 (最初に残す時に 1 回だけ書く。連携を解除すると消す)
* パスワードと API トークンの記録 ([docs/AUTH.md](docs/AUTH.md))、外部サービスの Client ID と refresh token ([docs/SERVICES.md](docs/SERVICES.md))。抜けるカードに置くと他の機器で読めてしまうことと、全消去でパスワードまで消えないようにするため

| SD カードのパス | 中身 |
|---|---|
| `loupedeck/config.json` | 設定 |
| `loupedeck/config.json.bad` | 壊れていた設定の控え (最新の 1 つ) |
| `loupedeck/config.json.format-N` | 形式の番号が N の設定の控え (変換する前のファイル) |
| `loupedeck/history/NNNNNN.json` | 以前の設定 (番号が大きいほど新しい) |
| `loupedeck/icons/*.rgb565` | アイコン |
| `loupedeck/fonts/label.ttf` | ラベル用フォント |
| `loupedeck/scripts/*.be` | スクリプト |
| `loupedeck/script-data.json` | スクリプトが `ld.save` した値 (1 行に 1 つ) |
| `loupedeck/crash/NNNNNN/` | 落ちた時の記録 (`report.txt`) とその時のスクリプト。直近 20 件 |
| `loupedeck/cache/covers.bin` | 一度表示したジャケットの画像 (8 MB 固定、暗号化)。消してもよい。次に表示する時に取り直す ([docs/SPOTIFY.md](docs/SPOTIFY.md)) |
| `loupedeck/pclink.tok` | PC エージェントとのペアリングの記録 (接続用のトークンを含む。カードを使わなくなったら、下の「[SD カードを使わなくなったら](#sd-カードを使わなくなったら)」のとおりに消す) |
| `loupedeck/flash-taken-over.txt` | 内蔵フラッシュからの引き継ぎが済んだ印 (消すと、`config.json` がない時に古い設定が戻る) |

* **電源断**: `X.tmp` に書き切ってから、同じ内容で `X` を上書きし、`X.tmp` を消す。途中で電源が切れた場合は、次の起動で書き切れている `X.tmp` から `X` を作り直す (書き切れていなければ捨てる)。FAT の改名は途中で電源が切れると 2 つの名前が同じ中身を指すため、使わない。
* **設定の履歴**: 設定を変えて保存するたびに、前の設定が 1 世代残る。Web UI の「本体の設定」の「前の設定に戻す」から戻せる。`history` を超えた古い世代は、次に保存した時に消える (0 にすると全て消える)。日時はブラウザが `X-LD-Time` ヘッダ (UNIX 秒) で送ったものを使う。機器には電池付きの時計がなく、起動後に SNTP で合わせる。SNTP で合う前に Web UI にログインした時は、そのブラウザの時刻で合わせる (合った後は変えない)。カード上のファイルの日時は UTC で書くため、PC で開くと日本時間より 9 時間前に見え、PC で編集した `config.json` は履歴に 9 時間後の日時で並ぶ (順番は番号で決まるので変わらない)。
* **以前のファームウェアからの引き継ぎ**: 初めて使うカードで `config.json` がなく、内蔵フラッシュ (LittleFS) に以前の設定がある場合は、設定・アイコン・フォント・スクリプト・PC エージェントとのペアリング (一度でも解除か全消去をした機器では写さない) をカードに写してから起動する。フラッシュ側は読むだけで変えない。カードに既にある同じ名前のファイルは上書きしない。写せなかった場合は初期設定を RAM 上だけで使い (`main.be` は自動で動かさない)、次の起動でやり直す。それまで設定の保存は 409 で断る (引き継ぎを諦めるなら全消去する)。引き継ぎはカードごとに 1 回だけなので、後で古い内容が戻ることはない。FAT は大文字と小文字を区別しないため、`Lib.be` と `lib.be` のように大文字・小文字だけが違うファイルは片方だけ写す。登録する時も、大文字・小文字だけが違う名前が既にあれば 409 で断る。
* **スクリプトのデータ**: `script-data.json` は、形が崩れていれば `script-data.json.bad` に写してから空で始め、読み取れなければ (メモリ不足も含む) 上書きしないように、次の起動か全消去まで `ld.save` を `io_error` で断る。PC で編集する時は 1 行に 1 つの形を保つ。
* **カードが抜けた時**: カード検出の配線がないため、書き込みに失敗してカードが応答しない時に抜けたと判断する。要求元へエラーを返した後に再起動し、キー上に「SDカードを挿してください」と表示する。
* **設定の形式**: `config.json` の `format` を、ファームウェアが扱う番号 (`components/config/config_format.h` の `CONFIG_FORMAT`) と比べる。
  * **小さい (古い形式)**: 元のファイルを `config.json.format-番号` に控えてから (番号ごとに最新の 1 つ)、1 つずつ順に変換して書く (`config_converted_from` が元の番号)。控えるか書くのに失敗した時は `config.json` を変えず (上書きの途中で失敗した時は控えから元に戻す)、変換した設定を RAM 上で使い、次の起動でやり直す (`config_convert_failed=true`)。カードが壊れていて元にも戻せない時は、書き切れている変換後の設定を次の起動で書く (元の設定は控えにある)。履歴から戻す設定、`PUT /api/config`、バックアップの読み込みも、古い形式なら変換する。
  * **大きい (新しすぎる形式)**: ファームウェアのほうが古いので、`config.json` に触らずに起動を止める ([`docs/UPGRADE.md`](docs/UPGRADE.md))。Web UI や API から受け取った設定・バックアップ・履歴なら、今の設定を変えずに 400 で断り、「ファームウェアを新しくしてから読み込み直してください」と案内する (REQ-0052)。どちらも 32KB + 128 バイトより大きいものは番号を読まないので、カードの設定は壊れているもの (下の `.bad`)、受け取った設定は大きすぎるものとして扱う。
  * **番号を上げる時**: 新しいファームウェアが書く設定を、前のファームウェアが受け付けないか読み違えるなら (新しい種類の値、項目の移動や改名など)、`CONFIG_FORMAT` を 1 上げ、`config_format.c` に変換を足す。前のファームウェアが無視してよい項目を足すだけなら上げない。
* **設定が壊れている** (JSON として読めない、`format` が番号でない、検証を通らない) 場合、`config.json.bad` に写し (最新の 1 つだけ保持)、`config.json` は変えずに初期設定を RAM 上だけで使う (`degraded=true`、`config_bad_saved=true`。Web UI に警告を出す)。部品が起動しなかっただけなら次の起動で元に戻り、Web UI で保存した時に初めて置き換わる (JSON として読める設定なら、置き換える時に「設定の履歴」にも入る)。`config.json.bad` に写せない場合と、読み取りエラーの場合は `config_invalid_kept=true` になり、Web UI で保存すると退避をもう一度試し、だめなら警告どおり上書きする (`note` に残る)。ただし、前回の保存が途中で切れて `config.json.tmp` だけに完全な設定がある時は、上書きせず保存を 409 で断る (カードの空きを作って保存し直すか、全消去する)。
* **全消去** (`POST /api/storage/format`) が消すのは `loupedeck/` フォルダだけで、カードの他のファイルと NVS は残る。パスワードでログインしたセッションだけが行える。

`/api/state` の `storage` 例: `{"mounted":true,"degraded":false,"config_recovered":false,"config_bad_saved":false,"config_invalid_kept":false,"config_converted_from":0,"config_convert_failed":false,"migrate_failed":false,"migrated":false,"note":""}`
(`degraded`: カードにない初期設定で動いている、`migrated`: 今回の起動でフラッシュから写した)

`/api/state` の `nvs` 例: `{"read_only":false,"links_not_saved":false,"api_auth_not_saved":false}`
(`read_only`: 内蔵フラッシュの NVS を直せず、パスワード・API トークン・連携の変更を断っていて、落ちた記録も一覧に残らない、`links_not_saved`: 新しい連携情報を保存できておらず、再起動すると連携が切れることがある、`api_auth_not_saved`: 「API の認証」を必須に戻したことを保存できておらず、再起動するとオフに戻る)

### SD カードを使わなくなったら

SD カードを使わなくなったら、**Web UI の「本体の設定」の「最初の状態に戻す」にある「全消去する」を必ず押す**。カードにあるこの機器の設定とデータが全て消えて、初期設定に戻る。

1. 残したいものがあれば、先に「本体の設定」の「バックアップ」で保存する (フォントや設定の履歴などは入らない。入らないものは「全消去する」の上に出る)。
2. カードを本体に挿したまま、「全消去」と入力して「全消去する」を押す。
3. 「SD カードの設定とデータを全て消し、初期設定に戻しました。」とだけ出たら、本体の電源を切ってカードを抜く。違う文や、ほかの文も出た時は、その文のとおりにする。することが書かれていない時は、もう一度「全消去」と入力して「全消去する」を押す。

カードを人に渡すか捨てる時は、全消去の後に PC で、カード全体の上書き消去もする ([SD Memory Card Formatter](https://www.sdcard.org/downloads/formatter/) の「上書きフォーマット (Overwrite format)」など)。カードに置いたほかのファイルも全て消えるので、残したいものは先に PC に写し、開けることを確かめる。

「既定に戻す」はキー設定だけを戻すボタンなので、代わりにはならない。

### 本体に保存できない時の表示

パスワード・API トークン・連携などを内蔵フラッシュに保存できない時は、保存できていないことを、操作した場所に出す (REQ-0055)。断った操作のエラーには、どれも「再起動で直らなければ、ファームウェアを書き直してください。」と続ける。本体には原因を見分けられないので、案内は 1 つにしている。今は効いている変更が再起動で元に戻る時は、そのことも伝える。書き直しは `idf.py flash` で行う (`erase-flash` はしない)。設定も登録も残る (上の「書き込み直した時に残るもの」)。

| 操作・出来事 | 出る場所 | 結果 |
| --- | --- | --- |
| Web UI でのパスワードの設定・変更、API トークンの発行・無効化、API の認証をオフにすること | 操作した画面のエラー | 変更しない。今までのものが使える |
| サービスとの連携、Client ID の変更、連携情報の復元 | 操作した画面のエラー | 変更しない。今までの連携が使える |
| API の認証を必須に戻すこと | 操作した画面のエラーと、Web UI の上 | 今は必須になっている。再起動するとオフに戻る |
| 本体のボタンでのパスワードの初期化 | キー画面に赤で `RESET FAILED / RESTART / STILL FAILS? / REFLASH` | 初期化しない。今までのパスワードが使える |
| 連携先が裏で新しい更新トークンに替えた | Web UI の上と「連携」タブ | 今は使える。再起動すると連携が切れることがある。連携を使うたびに保存し直す |
| 連携の解除 | 操作した画面のエラーと「連携」タブ | 今は止まっている。再起動すると連携が戻る |
| PC アプリとの連携の解除 | 「連携」タブ (全消去で印だけ書けなかった時は「最初の状態に戻す」にも) | 今は止まっている。SD カードの登録を消せなかった時は、再起動すると連携が戻ることがある。内蔵フラッシュに印を書けなかった時は、別のカードを挿すと、以前のファームウェアの時の連携が戻ることがある |
| SD カードの全消去 | 「本体の設定」の「最初の状態に戻す」 | 動いていたスクリプトは止まらない。再起動すると、残っている設定や PC アプリとの連携が戻ることがある (消し始められなかった時は、今までの設定のまま)。もう一度全消去する |
| セーフモードの解除 (「スクリプト」の再読込と、「バックアップ」の復元と、全消去の最後) | 操作した画面のエラー | 解除しない。`main.be` は読み込まない |
| スクリプトが止まらずセーフモードに入った | 「本体の設定」の「スクリプト」のログ | 電源を切るとセーフモードが終わる |
| NVS を直せないか書き込めず、読むだけにした | Web UI の上 | 変更を断る。落ちた記録も一覧に残らない。再起動すると、直すことをもう一度試す。直らなければ、ファームウェアを書き直す |

断った変更が再起動の後に効くことや、登録が消えることは、下の「まだ足りない所」の場合を除いてない (`components/nvskeep` の `nvs_keep_save()`)。書く前に元の値を控え、書き込みが途中で失敗したり電源が切れたりしたら、控えから元に戻す。すぐに戻せない間も、使うのは元の値。

まだ足りない所:

* **保存を確定する途中で、フラッシュが書けも読めもしなくなった時**: そのまま再起動すると、断った変更が効いていることがある。一部だけが効くことや、登録が消えることはない。
* **NVS のページの消去が途中で止まった時**: 登録を別のページに移した後、元のページを消す途中で電源が切れるか失敗し、見出しだけが正しく残ると、NVS ライブラリが新しいほうを捨てて、登録が消えることがある。ESP-IDF の NVS の作りによるもの。

### 落ちた理由の調べ方

panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動すると、次の起動で記録が残る。スクリプトが繰り返し止まらず、再起動せずにセーフモードへ入った場合は、その場で残す。

1. Web UI の「本体の設定」の「落ちた記録」(または `GET /api/crashes`) で一覧を見る。直近 4 件の要点は、SD カードがなくても NVS に残る。
2. 「詳細」(`GET /api/crashes/{id}`、カードの `loupedeck/crash/NNNNNN/report.txt`、番号は一覧の `folder`) で、発生箇所・実行中のハンドラと組み込み関数・スクリプトの行 (組み込み関数の外で落ちた時は、最後に分かっていた行)・レジスタ・スタック・空きメモリ・直前の操作とログを見る。同じフォルダに、その時のスクリプトの写しがある。
3. アドレスをソースの行に戻すには、同じビルドの ELF が要る。`elf_sha256` が一致する ELF を使う (CI の artifact `firmware` に `.bin` と一緒に入っている)。artifact は 90 日で消え、作り直した ELF は一致しないので、機器に書き込んだ版の ELF は手元に残しておく。

```sh
riscv32-esp-elf-addr2line -pfiaC -e loupedeck-standalone.elf 0x4000beef   # mepc、ra、[stack] の 0x4 で始まる値
```

制約: 電源を抜くと、まだ保存していない手がかりは消える。カードの劣化を避けるため、スクリプトのログはカードに書かない。残るのは落ちた時の記録に入る直前の 16 行だけで、落ちなかったエラーは再起動すると消える。日時は、起動後に SNTP で時計が合うか、Web UI にログインするまでは「不明」になる。記録にはスクリプトの print の内容、スクリプト全文の写し、落ちた時のメモリの一部がそのまま入る。パスワードやトークンが含まれることがあるので、人に渡す前に中身を確認する。同じ場所で起動のたびに落ち続ける時は、最初の 1 件だけを記録して回数を数える (フラッシュの劣化を避けるため)。起動の途中 (カードを読む前) に落ちた時は、要点だけを NVS に残す。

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

## リリース

release-please が Conventional Commits からリリース用PR（ブランチ `release-please--branches--main`）を作り、そのPRをマージするとタグと GitHub Release が作られる。トークンは GITHUB_TOKEN を使うので、合鍵の管理はいらない。

今はプレリリース（RC）として出している。最初の版は `0.1.0-rc.1` で、GitHub Release には Pre-release の印が付く（`release-please-config.json` の `initial-version`・`versioning: prerelease`・`prerelease`）。以後は、`fix:`・`feat:`・破壊的変更のどれでも `0.1.0-rc.2`、`0.1.0-rc.3` と RC の番号だけが上がる。RC を外して `0.1.0` を出すときは、`release-please-config.json` の `prerelease` を `false` にして `main` に入れる（リリース用PRの版が `0.1.0` になり、Pre-release の印も付かなくなる）。最後の RC のあとに `fix:`・`feat:` が1つもないと、設定を変えただけではリリース用PRが作られないので、そのときは設定を変えるコミットの本文の末尾に `Release-As: 0.1.0` を付ける。そのあと RC に戻すなら `prerelease` を `true` に戻す（`fix:` なら `0.1.1-rc.1`、`feat:` なら `0.2.0-rc.1` から始まる）。なお、`0.1.1-rc.N` のように末尾が 0 でない RC のあとに `feat:` や破壊的変更が入ると `0.2.0-rc.N` になり、RC の番号は 1 に戻らない。1 から始めたいときは `Release-As: 0.2.0-rc.1` を付ける。`version.txt` は release-please が使う。ファームウェアの版（Web UI の `/api/state` の `version`）は `git describe` の結果で、リリースのタグからビルドした時に `v0.1.0-rc.1` のような番号になる（[`docs/UPGRADE.md`](docs/UPGRADE.md)）。

初回だけ、次の2つを設定する。

- Settings > Actions > General > Workflow permissions で「Allow GitHub Actions to create and approve pull requests」を有効にする。
- main のルールセットの必須チェックに `human-review-gate` を足す（通常のPRではスキップされて成功扱いになり、止まるのはリリース用PRだけ）。足さないと、CI を動かし忘れたままリリース用PRをマージできてしまう。必須チェックを足すと、そのチェックがまだ付いていない既存のPRはマージ待ちのままになるので、閉じて開き直すか `main` を取り込んでチェックを付ける。
- 同じ必須チェックに `pr-checks`（プルリク本文の「作業時チェック」）を足す。リリース用PRは確かめる対象から外れ、成功になる。

GITHUB_TOKEN で作られたり更新されたりしたリリース用PRでは、CI は承認待ちとして作られ、自動では動かない。リリース用PRの画面で、書き込み権限のある人が「Approve workflows to run」を押すと動く。Actions 画面の「Run workflow」（workflow_dispatch）で付いたチェックは必須チェックとして数えられないので、その代わりにはならない。マージする直前に、次の手順で CI を動かす。

1. `main` の先頭のコミットで release-please の実行が成功して終わっていることを確かめる。次の1つ目の出力が `completed success <2つ目の出力>` ならよい。先頭と違うコミットが出たら（push 直後でまだ一覧に出ていない）、数秒待って取り直す。`success` でなければ、原因を見てから進める（失敗した実行のあとでは、直近のコミットがリリース用PRに反映されていない）。

   ```bash
   gh api "repos/windschord/loupedeck-standalone/actions/workflows/release-please.yml/runs?branch=main&event=push&per_page=1" \
     --jq '.workflow_runs[0] | "\(.status) \(.conclusion) \(.head_sha)"'
   gh api repos/windschord/loupedeck-standalone/commits/main --jq .sha
   ```

   release-please の実行中にリリース用PRを操作すると、release-please がリリース用PRを作り直したり、取り込みを上書きしたりする。PRが二重になったら、古い方は閉じたままにして、新しい方で2からやり直す。
2. リリース用PRが `main` に追いついているかを見る。遅れていれば `gh pr update-branch <番号>`（REST なら `gh api -X PUT repos/windschord/loupedeck-standalone/pulls/<番号>/update-branch`）で取り込む（人の操作なので、これで CI が動く）。確認記録だけのマージ（`docs:`）では release-please がリリース用PRを更新しないことがあるので、このときも取り込む。
3. 追いついていて CI がまだ動いていなければ、人がリリース用PRの画面で「Approve workflows to run」を押す（承認待ちの実行がまとめて動く）。
4. リリース用PRで、`firmware`・`host-tests`・`stage1-spec`〜`stage4-acceptance`・`human-review-gate`・`pr-checks` がすべて通ったことを確かめる。`human-review-gate` が落ちたら、実機確認をやり直して確認記録を `main` に入れ、1からやり直す。通ったのにマージ欄が必須チェックを待ったままなら、承認で動かしたチェックが必須チェックに数えられていない。そのときは下の「承認で動かしたチェックが数えられないとき」に切り替える。
5. マージの直前に、リリース用PRがまだ `main` に追いついていることを確かめる（遅れていれば1から）。release-please がリリース用PRを更新した場合も、新しいコミットのCIはまた承認待ちになるので1からやり直す。
6. リリース用PRのマージは人が行う。3の承認も人が画面で行う。Claude が1・2・4・5を代行したときは、結果を伝えて承認やマージを待つ。

承認で動かしたチェックが必須チェックに数えられるかは、まだ確かめていない（公式文書に書かれていない）。最初の実際のリリース用PRで、手順4のときにマージ欄を見て確かめる。確かめられるのは、3の承認だけで CI を動かした回に限る（2で取り込んだ回は人の操作で動いているので、確かめたことにならない）。結果が出たら、この段落を書き換える。

### 承認で動かしたチェックが数えられないとき

リリース用PRを下書きで作らせ、人が「Ready for review」を押したときに CI を動かす。ワークフロー（build・quality-gates・release-please・pr-checks）は、すでに `ready_for_review` でも動くようにしてある。

- `release-please-config.json` に `"draft-pull-request": true` を足して `main` に入れる。以後、新しく作られるリリース用PRは下書きになる。すでに開いているリリース用PRは下書きにならないので、「Convert to draft」で下書きに戻してから次に進む。
- 手順3の代わりに、リリース用PRの画面で「Ready for review」を押す（人の操作なので、これで CI が動く）。
- Ready for review のあとで release-please がリリース用PRを更新したら、そのコミットのCIは動いていない。リリース用PRを下書きに戻して（「Convert to draft」）、もう一度「Ready for review」を押す。
- どちらの方法も使えないときは、リリース用PRを閉じて開き直しても CI が動く（`gh pr close <番号> && gh pr reopen <番号>`）。

`ready_for_review` で動くようにしたので、通常のPRも下書きから Ready for review にすると、同じコミットで CI がもう一度走る（結果は変わらない）。

## ステータス / 未検証事項

* **実機未検証**。プロトコルは上流ソースとテストベクタから実装 (`docs/PROTOCOL.md`)。ソース中の `// VERIFY:` を参照。
* スクリプト (Berry): ビルドとホストの煙テスト (スタブ `ld`/`net`) のみ。実機での動作、PSRAM 使用量、`net.http` の実通信、協調停止/強制停止・セーフモード (RTC_NOINIT + NVS)・`esp_restart` フォールバック・スタックガード (32KB で十分か、RISC-V での実使用量) は**ホストでのみ検証** (実機未検証)。
* ダイヤル横の画面 (#31): 座標計算 (`ld_side_slot`)・バー長/値の整形・設定検証・`ld.knob_*` の引数検証はホストテスト済み。**左右 60px の列が実機で指定位置 (x=0 / x=420) に出ること、ノブ ID と画面位置の対応 (1..3 が左列の上から、4..6 が右列の上から)、60x90 アイコンとバー/数字の見た目・可読性、複数 FRAMEBUFF 後の単一 DRAW での反映は実機未検証** (`hw-verify`)。
* ラベル描画 (LVGL) はホスト上でも実機上でも**画像を目視確認していない** (ビルドのみ確認)。PSRAM 上の LVGL/TTF のメモリ使用量・描画時間も未計測。
* 堅牢化 (`fix/hardening`) の実機未検証項目: USB 切断/`CDC_ACM_HOST_ERROR`/ack 連続失敗時の自動再接続、遅延 ack の誤マッチ防止、`/api/actions/test` のワーカー待ち、`.bad` 退避、TTF アップロード時のパーサ検証 (PSRAM/スタック消費) はホストでは検証できず、実機で確認が必要。
* 主な VERIFY: CDC-ACM インターフェース番号と 256000bps ライン設定の要否、DTR/RTS、P4 の USB OTG (HS/FS)、複数 FRAMEBUFF 後の単一 DRAW、126〜255 バイトペイロードのフレーム形式、Ethernet ピン。

## ロードマップ

* ~~Phase 3: LVGL でキーのラベル描画~~ (実装済み。実機未検証)
* ~~Phase 4: 組み込みスクリプト (Berry)~~ (実装済み。実機未検証)
* OTA (パーティションは余白あり)、複数アクション/マクロ、Live S 向けグリッド編集
