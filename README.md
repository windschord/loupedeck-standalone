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
* **重要: USB-A ポートの VBUS に 5V が供給されること。** ボードによっては USB 5V 出力が電源経路/ジャンパ/スイッチ経由になっている。手元の実機では、給電ハブなどを挟まず USB-A に直結して Loupedeck Live が動くことを確認した (2026-12-23、確認用PR #68 の版)。別のボードでは回路図で確認すること。電源は Ethernet PoE でなく USB-C 等から十分な電流 (Loupedeck + ボードで 1A 目安) を確保する。
* USB ホストが P4 の High-Speed / Full-Speed どちらの OTG に結線されているか未確認 (VERIFY)。Loupedeck Live は FS デバイスのはず。
* Ethernet のピン (Kconfig `Loupedeck-Standalone Ethernet`、`idf.py menuconfig`):

  | 項目 | 既定値 |
  |---|---|
  | MDC / MDIO | GPIO31 / GPIO52 |
  | PHY RST | GPIO51 |
  | PHY アドレス | 1 |
  | RMII REF_CLK | GPIO50 (P4が出力) |

  これは ESP32-P4-Function-EV-Board の値で、Waveshare ボードの回路図/Wiki との照合は**未実施 (TODO)**。リンクが上がらない場合はまずここを疑う。
* **SD カード (必須)**: 本体の TF カードスロットに FAT32 のカードを挿す。カードがないと起動せず、キー上に「SDカードを挿してください」と表示し、挿すと自動で再起動する。FAT 以外のカード (exFAT、未フォーマット) では「SDカードを読めません FAT32でフォーマットしてください」と表示する。接触不良などで中身を読み取れない時は、カードが無事かもしれないのでフォーマットは勧めず「挿してください」のほうを出す。ファームウェアがカードをフォーマットすることはない。64GB 以上のカードは出荷時 exFAT が多い。パーティション表は MBR (市販のカードの標準) に限る。GUID (GPT) のカードは中身が FAT32 でもフォーマットを求める表示になる。ピン (Kconfig `Loupedeck-Standalone SD card`):

  | 項目 | 既定値 |
  |---|---|
  | CLK / CMD | GPIO43 / GPIO44 |
  | D0 / D1 / D2 / D3 | GPIO39 / GPIO40 / GPIO41 / GPIO42 |
  | カード電源スイッチ (Low で ON) | GPIO45 |
  | I/O 電源 | 内蔵 LDO チャネル 4 (3.3V) |

  [Waveshare の回路図](https://files.waveshare.com/wiki/ESP32-P4-ETH/ESP32-P4-ETH-datasheet.pdf)で確認した値。カード検出ピンは配線されていない。実機でのマウントは**未確認**。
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
パーティション (16MB): nvs / phy_init / factory 3MB / littlefs 4MB (`partitions.csv`)。残りの約9MBは OTA 用に空けてある。littlefs は以前のファームウェアの設定を読み出すためだけに残している。

起動後、DHCP で IP を取得し、`http://loupedeck-standalone.local/` (mDNS) で Web UI にアクセスできる。

> **ホスト名について**: mDNS / DHCP のホスト名は `idf.py menuconfig` → `Loupedeck-Standalone Ethernet` → `LDP_HOSTNAME` (既定 `loupedeck-standalone`) で決まる。カスタムのホスト名を使う場合や、古い `sdkconfig` (旧名称 `loupedeck-p4` など) を引き継いでビルドする場合は、**ビルド・書き込みの前に** `LDP_HOSTNAME` を確認/変更すること。`sdkconfig` に保存済みの値が優先されるため、既定値を変えても反映されず、上記 URL で接続できないことがある (その場合は `idf.py menuconfig` で直すか `sdkconfig` を削除して `idf.py set-target esp32p4` からやり直す)。

## 構成

| ディレクトリ | 役割 |
|---|---|
| `main/` | `app_main`: NVS, event loop, 各コンポーネント初期化、イベント配線、UIタスク |
| `components/loupedeck/` | USBホスト + CDC-ACM、ハンドシェイク、0x82フレーミング、RX再構成、API、イベント |
| `components/netif_eth/` | 内蔵EMAC + IP101、DHCP、mDNS (`loupedeck-standalone`) |
| `components/storage/` | SD カード (SDMMC 4bit, FAT) のマウント (`/sd`)、電源断に耐えるファイルの置き換え、カードがない時のキー表示 |
| `components/config/` | `config.json` の読込・検証・保存、内蔵フラッシュからの引き継ぎ |
| `components/crashlog/` | 落ちた理由の記録: RTC メモリに手がかりを置き、次の起動で NVS と SD カードに残す |
| `components/actions/` | アクションレジストリ (`http`, `mqtt`, `wol`, `page`) とワーカータスク |
| `components/berry/` | Berry 言語 (git submodule, upstream master `9f6fbc9`) のラッパー。`berry_conf.h` とビルド時の定数テーブル生成 |
| `components/script/` | スクリプト実行: 専用タスク、`ld`/`net` モジュール、`script` アクション、スクリプト保存 |
| `components/render/` | 90x90 RGB565 キー画像の合成 (背景色 + アイコン + LVGL v9 によるラベル) |
| `components/webui/` | REST API と埋め込み Web エディタ |
| `docs/PROTOCOL.md` | プロトコルの調査結果 (上流 foxxyz/loupedeck の行番号つき) |

スレッド方針: USB の受信コールバックは**ブロックしない** (イベントを `esp_event_post(..., 0)` するだけ)。アクションは専用ワーカータスク、描画は UI タスクで実行する。

## 設定 (SD カードの `loupedeck/config.json`)

```json
{
  "brightness": 6,
  "history": 10,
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
                    "press": { "type": "page", "delta": 1 } }
    ],
    "buttons": [ { "index": 0, "color": "#FF0000", "action": { "type": "wol", "mac": "aa:bb:cc:dd:ee:ff" } } ]
  }]
}
```

* `brightness`: 0..10。`history`: 残す設定の世代数 0..100 (既定 10)。`active_page` は起動時のページ (ページ切替は実行時のみで保存しない)。
* `saved_at`: この設定を保存した日時 (UNIX 秒)。保存した時に機器が書くので、PUT で送っても、手で書き換えても、次の保存で置き換わる。Web UI の保存ボタンの隣に「最後に保存: 2026/12/22 14:05:30」のように表示し、分からない時は「記録なし」と表示する。機器に時計がないため、保存を押したブラウザの時計の時刻を使う。内容が変わらない保存では書き込まず、日時も変わらない。
* キー `index`: 0..14 (機種によらず同じ範囲で検証する。Live が使うのは 0..11 で行優先 4x3、Live S は 0..14)。キーは**タップ(タッチ開始)**で `action` を実行。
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

[Berry](https://github.com/berry-lang/berry) (upstream master `9f6fbc9`, git submodule `components/berry/berry`。v1.1.0 は `json.load` のスタック確保バグ (深いネストでヒープ破壊) を含み、修正を含む tag がまだ無いため master の特定コミットに固定) を組み込み、ノブ・ボタン・タッチ・HTTP の結果に応じた処理やキー表示の更新を書ける。
Web UI の「スクリプト」タブ (または `PUT /api/scripts/main.be`) で編集し、`POST /api/scripts/reload` (UI の「保存して再読込」) で反映する。起動時に `loupedeck/scripts/main.be` があれば自動で読み込む。

### 仕組みと制約

* Berry VM は**専用タスク `script` だけ**が触る。USB/イベントループ側は `xQueueSend(…, 0)` でイベントを積むだけでブロックしない (キュー満杯時は破棄しログに警告)。スクリプト側に該当ハンドラが無いイベントは積みもしない。
* VM のヒープは **PSRAM のみ** (`script_alloc.c`: 内部 RAM へのフォールバックなし) で、上限付きカウントアロケータ経由。上限は menuconfig `LDP_SCRIPT_HEAP_MAX_KB` (既定 2048KB)。超えると Berry が `memory_error` を投げる (スクリプトが `var` でグローバルに溜め込んだ分は reload まで解放されない)。上限の手前に GC 用の余裕 (上限/32) を残す。
* ファイル/OS/`sys`/共有ライブラリ/バイトコード読み書きは**無効** (`berry_conf.h`)。ファイルは `ld.include("name")` (= `loupedeck/scripts/name.be`) だけ。使えるモジュール: `string json math time global gc introspect strict` と `ld` `net` (`import` 不要でグローバルとしても見える)。
* **暴走対策 (協調停止。タスクの kill はしない)**:
  1. VM のハートビート (約 16k 命令ごと、命令の境界でのみ実行) が実時間を見て、1 ハンドラあたり `LDP_SCRIPT_BUDGET_MS` (既定 3000ms) を超えると `timeout_error` を投げる (`net.http` 等の待ち時間は数えない)。期限を過ぎている間は**ハートビートのたびに**再度投げる。
  2. `try/except` で握り潰して回り続けても、期限から 500ms 後には VM が最上位の保護呼び出しへ `longjmp` で強制的に戻り、**VM を破棄**する (スクリプトの状態は失われ、`main.be` を自動で再読込。2 回連続、または `main.be` の読み込み中に起きた場合は再読込せずセーフモードへ)。ネイティブ関数の途中では止まらない (命令境界のみ) ので、ロック保持中に止まることはない。
  3. それでもハンドラが戻らない場合 (ネイティブ呼び出しで固まる等) のみ、監視タイマーが `esp_restart()` する (ログに理由を残し、次の起動はセーフモード)。`net.http` 中は猶予を 60 秒に延ばす。
  VM を触るのは `script` タスクだけ (監視タイマーは VM に触らない)。
* **スタック/再帰対策**: `script` タスクのスタックは 32KB 以上 (menuconfig `LDP_SCRIPT_TASK_STACK`, 既定/下限 32768)。Berry は `tostring`/JSON/比較などで C 再帰するため、(a) `ld.include` のネストは 4 段まで (`include_error`)、(b) アロケータがタスクスタックの残りを見張り、残り 8KB を切ると確保に失敗させて Berry の `memory_error` に変換する (巨大にネストしたデータの `str()`、`tostring()` の自己再帰など。再帰の各段で確保が起きることを利用)。確保を伴わない再帰 (ネストしたリストの `==` / `!=`) は、Berry の `be_assert` (`berry_conf.h` で `BE_DEBUG=1` にして有効化) に仕込んだスタック検査で同じ `memory_error` にする。`json.dump` は事前に値の木を走査して **ネスト 32 段超 (循環を含む)・走査 8192 値超・list/map 以外のインスタンス (ユーザー定義 `tostring` がダンプ中に走るため) を `value_error` で拒否**する、(c) Berry の値スタックは `BE_STACK_TOTAL_MAX`、構文解析は `BE_MAX_PARSER_DEPTH`=25 で制限。`json.load` も文字列を事前走査して **ネスト 32 段超を `value_error` で拒否**する (HTTP 応答など外部入力の保護。Berry 本体側の修正も取り込み済み)。
* **セーフモード**: 前回の起動が **panic / ウォッチドッグ (`esp_reset_reason`) でスクリプト実行中に落ちた**場合、または上記の強制停止が繰り返された場合、`main.be` は自動では読み込まれない (RTC_NOINIT の実行中フラグ + NVS に永続化)。Web UI/API は先に起動するので、`main.be` を直すか消して `POST /api/scripts/reload` (ユーザー操作の reload はセーフモードを解除して実行する。再び落ちれば次の起動で再度セーフモード) するか、`POST /api/scripts/safe_mode/clear` で解除する。状態は `GET /api/scripts/log` の `safe_mode` で見える。起動順は Web UI → `ld_init()` → スクリプト読み込み。NVS への保存に失敗した場合 (監視タイマーによる再起動の直前など) は RTC メモリのマーカーが再起動後の起動をセーフモードにする (電源断では消える)。`safe_mode/clear` は NVS に保存できなかったら 500 を返し、セーフモードのまま残る。
* **ヒープ破棄時のデストラクタ**: VM の破棄 (reload/強制停止) では、スクリプトが定義した `deinit` は**呼ばない** (呼ぶと、そこで無限ループ/例外されたときにファームが止まるため)。
* `net.http` は `script` タスク上で同期実行。`timeout_ms` (既定 5s, 最大 15s) は**リクエスト全体**の期限 (DNS・接続・TLS・送信・ヘッダ・本文を含む)。ESP-IDF の `esp_http_client_read()` は内部で recv を繰り返すため、1 バイトずつ少しずつ送るサーバーだと 1 回の呼び出しが期限を超えて続く。そのためリクエストは使い捨ての補助タスク (`script_http`, スタック 12KB) で実行し、`script` タスクは期限で待つのをやめて `status 0` + `"error":"timeout"` を返す (補助タスクは小さな読み取り単位ごとに中止フラグを見て自分で終了し、接続と確保した領域を解放する。期限後に残るのは最大 1 回の読み取り (64 バイト分の recv。ブロック中の recv は IDF 5.4.1 にソケットを取得する API が無く中断できないので、その recv の自身のタイムアウトまで生きる) だけ。同時に存在する補助タスクは 2 つまでで、超えると `net.http` は即座に `"error":"busy"` を返す。期限を過ぎてから完了した結果は成功として返さず `timeout` にする)。ホスト環境では実行できず、ファームウェアのビルドでのみ検証している。**実行中は他のイベントが待たされる** (キューに積まれる)。アクションワーカーは経由しないのでデッドロックしない。レスポンスボディは先頭 16KB まで (超過分は切り捨て、エラーではない)。接続/ヘッダ/本文受信の失敗・Content-Length に満たない切断・期限切れ・メモリ不足は `status == 0` と `"error"` で返る (404 などの正常な応答は通常どおり `status` で返る)。
* **ラベル/背景色/ボタン色/明るさの上書きはオーバーレイ**: 設定 (`config.json`) の上に実行時だけ重ね、**保存しない**。再起動、`reload` (オーバーレイ全消去) で消える。Web UI で設定を保存しても維持される。キーの上書きはページ番号ごと (省略時は呼んだ時点のアクティブページ)、ボタン色と明るさは全ページ共通。設定にないキーにも表示できる。
* `ld.label` 等で変更すると、**ハンドラ終了時に 1 回**自動で再描画を要求する (描画は既存の署名方式: 変化したキーだけ)。`ld.redraw()` はその場で要求する。要求がイベントキュー満杯で届かなかった場合は「再描画待ち」を保持し、`script` タスクが約 200ms ごとに再試行する。
* 設定済みのアクション (`http` 等) とスクリプトのイベントは**両方**実行される (スクリプトは設定アクションを抑止しない)。

### API リファレンス

`ld` (デバイス)

| 関数 | 説明 |
|---|---|
| `ld.label(key, text [, page])` | キーのラベルを上書き (UTF-8, 47 バイト)。`text` は文字列/数値/bool、`nil`/`""` で空表示 |
| `ld.bg(key, "#RRGGBB" [, page])` | キーの背景色を上書き |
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

Web UI のキー編集パネルからもアップロード/削除できる。`loupedeck/fonts/label.ttf` が存在すればそれを (LVGL tiny_ttf で、14/20/28px の 3 サイズとして) 使い、無ければ内蔵フォントを使う。TTF に無い文字は内蔵 Montserrat にフォールバックする。

* **メモリ**: TTF ファイル全体を PSRAM に読み込んで保持する (tiny_ttf はデータポインタを直接参照する)。さらにグリフキャッシュが 3 サイズ分 PSRAM に確保される。フル版の Noto Sans JP (数MB) は上限 (3MB) を超えるので、使う文字のサブセットを作ること (数十〜数百KB が目安)。アップロードには SD カードにファイルの 3 倍＋64KB の空きが必要 (途中で失敗しても今のフォントを失わないように、写しを作ってから置き換えるため)。
* **対応フォーマット**: TrueType アウトライン (`glyf`+`loca`) の `.ttf` のみ。OpenType-CFF (`OTTO` / `CFF ` / `CFF2`) は拒否される。cmap は Unicode サブテーブル (format 0/4/6/12) が必要。カーニングは無効化している。
* **アップロード時の検証** (サイズ 1KB〜3MB → `render_ttf_check` → 描画と同じローダ (LVGL tiny_ttf) での試行パース。通らなければ 400): stb_truetype が参照するオフセット (sfnt テーブルディレクトリ、cmap の全エンコードレコードと選択サブテーブルの内部カウント・glyphIdArray の到達範囲・参照グリフ ID < numGlyphs、maxp、head の indexToLocFormat、loca の長さ・単調性・glyf 長以内、hhea/hmtx の長さ) がすべて範囲内かを確認し、不正なら拒否する。
* **残存リスク**: 検証は `glyf` 内の個々のグリフデータ (輪郭点数・フラグ・座標) までは解析しない。stb_truetype は悪意あるフォントを想定した設計ではないため、描画時の範囲外読み出しを完全には防げない。**信頼できるフォントだけをアップロードすること** (Web UI/API は認証なしの LAN 内利用前提)。
* フォントのアップロード/削除後は自動で全キーを再描画する。

## REST API

| メソッド | パス | 内容 |
|---|---|---|
| GET | `/` | Web UI (単一HTML埋め込み) |
| GET | `/api/config/history` | 以前の設定の一覧 (新しい順)。`[{"id":12,"time":1766366000}]`。`time` は保存日時 (UNIX 秒、不明なら 0) |
| GET | `/api/config/history/{id}` | その世代の設定 |
| POST | `/api/config/history/{id}/restore` | その世代の設定に戻す。戻す前の設定は履歴に残る。`history` の値は変わらない |
| GET | `/api/crashes` | 落ちた記録の要点。直近 4 件、新しい順 |
| GET | `/api/crashes/{id}` | 記録の全文 (text/plain)。カードになければ NVS の要点だけを返す。どちらにもなければ 404 |
| GET / PUT | `/api/config` | 設定の取得 / 検証して保存 (不正なら 400 + `{"error"}`)。保存後に画面を再描画。保存の応答は `{"ok":true,"history":true,"changed":true,"saved_at":1766366000}` で、内容が同じで書き込まなかった時は `changed` が `false`、カードの空きが足りず前の設定を履歴に残せなかった時は `history` が `false` |
| GET | `/api/state` | IP, Loupedeck 接続状態/モデル/FW, ページ, 設定を保存した日時 `saved_at` (不明なら 0), ヒープ, `storage` (下記) |
| GET | `/api/icons` | アイコン一覧 |
| GET / POST / DELETE | `/api/icons/{name}` | アイコン取得 / 登録 (ボディは **16200バイト** の RGB565 LE 90x90 生データ) / 削除 |
| GET / POST / DELETE | `/api/fonts/label.ttf` | ラベル用フォントの状態 / 登録 (ボディは TTF 生データ, 1KB〜3MB) / 削除。変更後は全キー再描画 |
| GET | `/api/scripts` | スクリプト一覧 `[{name,size}]` |
| GET / PUT / DELETE | `/api/scripts/{name}.be` | スクリプト取得 (text/plain) / 保存 (ボディはソース, 32KB まで) / 削除 |
| POST | `/api/scripts/reload` | VM を作り直して `main.be` を再実行。`{"ok":true}` または `{"ok":false,"error":"..."}` |
| POST | `/api/scripts/safe_mode/clear` | セーフモードを解除 (次の reload/起動で `main.be` を読む)。`{"ok":true}` |
| GET | `/api/scripts/log?since=N` | 直近の print/エラー (リングバッファ 64 行。RAM だけに持ち、再起動で消える) `{"next":N,"safe_mode":bool,"lines":[{seq,t,msg}]}`。`since` が最新より大きい (再起動した) 場合は最古の行から返す |
| POST | `/api/actions/test` | `{"action":{...}}` を検証し、アクションワーカー上で実行して結果を返す (最大 11 秒待つ。超えたら 504。アクション自体は裏で続行)。`script` タイプはスクリプトタスクでの関数の実行結果を待ち、関数が未定義・例外・強制停止なら 502 とその理由を返す |
| POST | `/api/storage/format` | SD カードの `loupedeck/` フォルダを消して初期設定で作り直す。ボディ `{"confirm":"FORMAT"}` 必須。設定とその履歴・アイコン・フォント・スクリプトとそのデータ・落ちた記録が全て消える (落ちた記録の要点は NVS に残る) |

アイコン名は `[A-Za-z0-9_-]{1,32}.rgb565` (`{name}` に拡張子が無ければ自動付与)。Web UI はブラウザ上で画像を 90x90 の RGB565 LE に変換してアップロードする。
**認証は未実装**: 信頼できる LAN 内でのみ使うこと。特に **スクリプト (`GET /api/scripts/{name}.be`) は認証なしで読める**ため、例のように Home Assistant の長期アクセストークンを `main.be` に書くと、API に到達できる誰でもそれを読める。認証 (#14) が入るまでは、LAN 内の全員に渡してよい権限のトークンだけを使い、https の接続先にすること。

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

### 保存先と config.json の保護

利用者のデータは全て SD カードの `loupedeck/` フォルダに置く。内蔵フラッシュの劣化を避けるため、動作中にフラッシュへ書くのは**スクリプトのセーフモードの印と、落ちた理由の要点 (どちらも NVS) だけ**で、それも落ちた時と解除した時に限る。

| SD カードのパス | 中身 |
|---|---|
| `loupedeck/config.json` | 設定 |
| `loupedeck/history/NNNNNN.json` | 以前の設定 (番号が大きいほど新しい) |
| `loupedeck/icons/*.rgb565` | アイコン |
| `loupedeck/fonts/label.ttf` | ラベル用フォント |
| `loupedeck/scripts/*.be` | スクリプト |
| `loupedeck/script-data.json` | スクリプトが `ld.save` した値 (1 行に 1 つ) |
| `loupedeck/crash/NNNNNN/` | 落ちた時の記録 (`report.txt`) とその時のスクリプト。直近 20 件 |
| `loupedeck/flash-taken-over.txt` | 内蔵フラッシュからの引き継ぎが済んだ印 (消すと、`config.json` がない時に古い設定が戻る) |

* **電源断**: `X.tmp` に書き切ってから、同じ内容で `X` を上書きし、`X.tmp` を消す。途中で電源が切れた場合は、次の起動で書き切れている `X.tmp` から `X` を作り直す (書き切れていなければ捨てる)。FAT の改名は途中で電源が切れると 2 つの名前が同じ中身を指すため、使わない。
* **設定の履歴**: 設定を変えて保存するたびに、前の設定が 1 世代残る。Web UI の「設定の履歴」から戻せる。`history` を超えた古い世代は、次に保存した時に消える (0 にすると全て消える)。機器に時計がないため、日時はブラウザが `X-LD-Time` ヘッダ (UNIX 秒) で送ったものを使う (機器の時計もこれで合わせる)。カード上のファイルの日時は UTC で書くため、PC で開くと日本時間より 9 時間前に見え、PC で編集した `config.json` は履歴に 9 時間後の日時で並ぶ (順番は番号で決まるので変わらない)。
* **以前のファームウェアからの引き継ぎ**: 初めて使うカードで `config.json` がなく、内蔵フラッシュ (LittleFS) に以前の設定がある場合は、設定・アイコン・フォント・スクリプトをカードに写してから起動する。フラッシュ側は読むだけで変えない。カードに既にある同じ名前のファイルは上書きしない。写せなかった場合は初期設定を RAM 上だけで使い (`main.be` は自動で動かさない)、次の起動でやり直す。それまで設定の保存は 409 で断る (引き継ぎを諦めるなら全消去する)。引き継ぎはカードごとに 1 回だけなので、後で古い内容が戻ることはない。FAT は大文字と小文字を区別しないため、`Lib.be` と `lib.be` のように大文字・小文字だけが違うファイルは片方だけ写す。登録する時も、大文字・小文字だけが違う名前が既にあれば 409 で断る。
* **スクリプトのデータ**: `script-data.json` は、形が崩れていれば `script-data.json.bad` に写してから空で始め、読み取れなければ (メモリ不足も含む) 上書きしないように、次の起動か全消去まで `ld.save` を `io_error` で断る。PC で編集する時は 1 行に 1 つの形を保つ。
* **カードが抜けた時**: カード検出の配線がないため、書き込みに失敗してカードが応答しない時に抜けたと判断する。要求元へエラーを返した後に再起動し、キー上に「SDカードを挿してください」と表示する。
* **設定が不正** (パース/検証失敗) の場合、旧ファイルを `config.json.bad` に退避 (最新の 1 つだけ保持) してから初期設定を書く。退避できない場合と、読み取りエラーの場合はファイルを変えず、初期設定を RAM 上だけで使う (`config_invalid_kept=true`。Web UI に警告を出す)。Web UI で保存すると退避をもう一度試し、だめなら警告どおり上書きする (`note` に残る)。ただし、前回の保存が途中で切れて `config.json.tmp` だけに完全な設定がある時は、上書きせず保存を 409 で断る (カードの空きを作って保存し直すか、全消去する)。
* **全消去** (`POST /api/storage/format`) が消すのは `loupedeck/` フォルダだけで、カードの他のファイルは残る。

`/api/state` の `storage` 例: `{"mounted":true,"degraded":false,"config_recovered":false,"config_bad_saved":false,"config_invalid_kept":false,"migrated":false,"note":""}`
(`degraded`: カードにない初期設定で動いている、`migrated`: 今回の起動でフラッシュから写した)

### 落ちた理由の調べ方

panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動すると、次の起動で記録が残る。スクリプトが繰り返し止まらず、再起動せずにセーフモードへ入った場合は、その場で残す。

1. Web UI の「スクリプト」タブの「落ちた記録」(または `GET /api/crashes`) で一覧を見る。直近 4 件の要点は、SD カードがなくても NVS に残る。
2. 「詳細」(`GET /api/crashes/{id}`、カードの `loupedeck/crash/NNNNNN/report.txt`、番号は一覧の `folder`) で、発生箇所・実行中のハンドラと組み込み関数・スクリプトの行 (組み込み関数の外で落ちた時は、最後に分かっていた行)・レジスタ・スタック・空きメモリ・直前の操作とログを見る。同じフォルダに、その時のスクリプトの写しがある。
3. アドレスをソースの行に戻すには、同じビルドの ELF が要る。`elf_sha256` が一致する ELF を使う (CI の artifact `firmware` に `.bin` と一緒に入っている)。artifact は 90 日で消え、作り直した ELF は一致しないので、機器に書き込んだ版の ELF は手元に残しておく。

```sh
riscv32-esp-elf-addr2line -pfiaC -e loupedeck-standalone.elf 0x4000beef   # mepc、ra、[stack] の 0x4 で始まる値
```

制約: 電源を抜くと、まだ保存していない手がかりは消える。カードの劣化を避けるため、スクリプトのログはカードに書かない。残るのは落ちた時の記録に入る直前の 16 行だけで、落ちなかったエラーは再起動すると消える。日時は、起動後に Web UI を一度開くとブラウザから設定される (それまでは「不明」)。記録にはスクリプトの print の内容、スクリプト全文の写し、落ちた時のメモリの一部がそのまま入る。パスワードやトークンが含まれることがあるので、人に渡す前に中身を確認する。同じ場所で起動のたびに落ち続ける時は、最初の 1 件だけを記録して回数を数える (フラッシュの劣化を避けるため)。起動の途中 (カードを読む前) に落ちた時は、要点だけを NVS に残す。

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

## リリース

release-please が Conventional Commits からリリース用PR（ブランチ `release-please--branches--main`）を作り、そのPRをマージするとタグと GitHub Release が作られる。トークンは GITHUB_TOKEN を使うので、合鍵の管理はいらない。

今はプレリリース（RC）として出している。最初の版は `0.1.0-rc.1` で、GitHub Release には Pre-release の印が付く（`release-please-config.json` の `initial-version`・`versioning: prerelease`・`prerelease`）。以後は、`fix:`・`feat:`・破壊的変更のどれでも `0.1.0-rc.2`、`0.1.0-rc.3` と RC の番号だけが上がる。RC を外して `0.1.0` を出すときは、`release-please-config.json` の `prerelease` を `false` にして `main` に入れる（リリース用PRの版が `0.1.0` になり、Pre-release の印も付かなくなる）。最後の RC のあとに `fix:`・`feat:` が1つもないと、設定を変えただけではリリース用PRが作られないので、そのときは設定を変えるコミットの本文の末尾に `Release-As: 0.1.0` を付ける。そのあと RC に戻すなら `prerelease` を `true` に戻す（`fix:` なら `0.1.1-rc.1`、`feat:` なら `0.2.0-rc.1` から始まる）。なお、`0.1.1-rc.N` のように末尾が 0 でない RC のあとに `feat:` や破壊的変更が入ると `0.2.0-rc.N` になり、RC の番号は 1 に戻らない。1 から始めたいときは `Release-As: 0.2.0-rc.1` を付ける。版は `version.txt` に書かれ、ファームウェアの版（Web UI の `/api/state` の `version`）になる。

初回だけ、次の2つを設定する。

- Settings > Actions > General > Workflow permissions で「Allow GitHub Actions to create and approve pull requests」を有効にする。
- main のルールセットの必須チェックに `human-review-gate` を足す（通常のPRではスキップされて成功扱いになり、止まるのはリリース用PRだけ）。足さないと、CI を動かし忘れたままリリース用PRをマージできてしまう。必須チェックを足すと、そのチェックがまだ付いていない既存のPRはマージ待ちのままになるので、閉じて開き直すか `main` を取り込んでチェックを付ける。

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
4. リリース用PRで、`firmware`・`host-tests`・`stage1-spec`〜`stage4-acceptance`・`human-review-gate` がすべて通ったことを確かめる。`human-review-gate` が落ちたら、実機確認をやり直して確認記録を `main` に入れ、1からやり直す。通ったのにマージ欄が必須チェックを待ったままなら、承認で動かしたチェックが必須チェックに数えられていない。そのときは下の「承認で動かしたチェックが数えられないとき」に切り替える。
5. マージの直前に、リリース用PRがまだ `main` に追いついていることを確かめる（遅れていれば1から）。release-please がリリース用PRを更新した場合も、新しいコミットのCIはまた承認待ちになるので1からやり直す。
6. リリース用PRのマージは人が行う。3の承認も人が画面で行う。Claude が1・2・4・5を代行したときは、結果を伝えて承認やマージを待つ。

承認で動かしたチェックが必須チェックに数えられるかは、まだ確かめていない（公式文書に書かれていない）。最初の実際のリリース用PRで、手順4のときにマージ欄を見て確かめる。確かめられるのは、3の承認だけで CI を動かした回に限る（2で取り込んだ回は人の操作で動いているので、確かめたことにならない）。結果が出たら、この段落を書き換える。

### 承認で動かしたチェックが数えられないとき

リリース用PRを下書きで作らせ、人が「Ready for review」を押したときに CI を動かす。ワークフロー（build・quality-gates・release-please）は、すでに `ready_for_review` でも動くようにしてある。

- `release-please-config.json` に `"draft-pull-request": true` を足して `main` に入れる。以後、新しく作られるリリース用PRは下書きになる。すでに開いているリリース用PRは下書きにならないので、「Convert to draft」で下書きに戻してから次に進む。
- 手順3の代わりに、リリース用PRの画面で「Ready for review」を押す（人の操作なので、これで CI が動く）。
- Ready for review のあとで release-please がリリース用PRを更新したら、そのコミットのCIは動いていない。リリース用PRを下書きに戻して（「Convert to draft」）、もう一度「Ready for review」を押す。
- どちらの方法も使えないときは、リリース用PRを閉じて開き直しても CI が動く（`gh pr close <番号> && gh pr reopen <番号>`）。

`ready_for_review` で動くようにしたので、通常のPRも下書きから Ready for review にすると、同じコミットで CI がもう一度走る（結果は変わらない）。

## ステータス / 未検証事項

* **実機未検証**。プロトコルは上流ソースとテストベクタから実装 (`docs/PROTOCOL.md`)。ソース中の `// VERIFY:` を参照。
* スクリプト (Berry): ビルドとホストの煙テスト (スタブ `ld`/`net`) のみ。実機での動作、PSRAM 使用量、`net.http` の実通信、協調停止/強制停止・セーフモード (RTC_NOINIT + NVS)・`esp_restart` フォールバック・スタックガード (32KB で十分か、RISC-V での実使用量) は**ホストでのみ検証** (実機未検証)。
* ラベル描画 (LVGL) はホスト上でも実機上でも**画像を目視確認していない** (ビルドのみ確認)。PSRAM 上の LVGL/TTF のメモリ使用量・描画時間も未計測。
* 堅牢化 (`fix/hardening`) の実機未検証項目: USB 切断/`CDC_ACM_HOST_ERROR`/ack 連続失敗時の自動再接続、遅延 ack の誤マッチ防止、`/api/actions/test` のワーカー待ち、`.bad` 退避、TTF アップロード時のパーサ検証 (PSRAM/スタック消費) はホストでは検証できず、実機で確認が必要。
* 主な VERIFY: CDC-ACM インターフェース番号と 256000bps ライン設定の要否、DTR/RTS、P4 の USB OTG (HS/FS)、複数 FRAMEBUFF 後の単一 DRAW、126〜255 バイトペイロードのフレーム形式、Ethernet ピン。

## ロードマップ

* ~~Phase 3: LVGL でキーのラベル描画~~ (実装済み。実機未検証)
* ~~Phase 4: 組み込みスクリプト (Berry)~~ (実装済み。実機未検証)
* OTA (パーティションは余白あり)、Web UI 認証、複数アクション/マクロ、Live S 向けグリッド編集、ノブ画面
