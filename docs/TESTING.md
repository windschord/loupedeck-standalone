# テストと品質保証

最終更新: 2026-12-16 (計測は `scripts/host_coverage.sh`、gcovr 8.9 / gcc)

## 1. 品質ゲート (CI)

| ゲート | 内容 |
|---|---|
| ファームウェアビルド | ESP-IDF v5.4.1 / esp32p4。自前コンポーネント (main, loupedeck, netif_eth, config, actions, render, webui, script) は `-Wall -Wextra -Werror` に加え `-Werror=deprecated-declarations -Werror=unused-function -Werror=unused-variable -Werror=unused-but-set-variable` (`cmake/ld_strict.cmake`)。Berry 本体・LVGL・managed components は対象外 |
| 警告 grep (安全網) | ビルドログに自前ソースパスの `warning:` があれば失敗 |
| ホストテスト | 全て `-Wall -Wextra -Werror`。`--coverage` でカバレッジを計測し、`$GITHUB_STEP_SUMMARY` に表示、HTML を artifact (`coverage-html`) に保存。**行カバレッジ閾値ゲート**: 合計が `LD_COV_MIN_LINE` (既定 88%) 未満なら失敗 (`scripts/host_coverage.sh`)。向上したら値を引き上げ、通すために下げない |
| 依存ロック artifact | CI が解決した `dependencies.lock` を artifact `dependencies-lock` として保存 |

### -Werror の正確な範囲

ESP-IDF は既定で `-Wno-error=unused-function` / `-Wno-error=unused-variable` / `-Wno-error=unused-but-set-variable` / `-Wno-error=deprecated-declarations` を全コンポーネントに付ける。個別の `-Wno-error=X` は一般の `-Werror` より優先されるため、`-Wall -Wextra -Werror` を足すだけではこの 4 種類は **エラーにならない** (警告のまま通る)。そのため `ld_strict.cmake` で `-Werror=<同名>` を明示し、IDF の既定より後ろに出力されるようにしている。`build/compile_commands.json` の実コマンドラインで `-Werror=...` が `-Wno-error=...` より後ろに出ること、および未使用 static 関数を 1 つ追加するとビルドが失敗することを確認済み。

その他の IDF 既定 (`-Wno-unused-parameter -Wno-sign-compare -Wno-enum-conversion`) は残っている。ホストテストは IDF を経由しないため `-Wall -Wextra -Werror` がそのまま効く。

### 依存の固定 (再現性)

managed component は全て `idf_component.yml` で CI が解決した版に `~x.y.z` (パッチ範囲) で固定している (2026-12-16 時点):

| 依存 | 固定 |
|---|---|
| espressif/mdns | ~1.16.0 (解決: 1.16.0) |
| espressif/usb_host_cdc_acm | ~2.4.1 (解決: 2.4.1) |
| joltwallet/littlefs | ~1.23.4 (解決: 1.23.4) |
| lvgl/lvgl | ~9.2.2 (解決: 9.2.2) |

`dependencies.lock` は `.gitignore` のままにしている。開発サンドボックスからコンポーネントレジストリに到達できず、ロックを生成・検証できないため。代わりに (1) 上記の `~` 固定で解決範囲を狭め、(2) CI が実際に解決したロックを artifact `dependencies-lock` に保存する。更新するときは CI の artifact で版を確認して `idf_component.yml` と本表を同時に更新する。

ローカル実行:

```sh
components/loupedeck/test/run_host_test.sh      # プロトコルテスト
components/script/test/run_host_test.sh         # Berry スモークテスト
scripts/host_coverage.sh [出力先]               # 両方 + gcovr (pip install gcovr)
```

## 2. 既存テストの内容

| テスト | 対象 | 内容 |
|---|---|---|
| `components/loupedeck/test/test_proto.c` | `ld_proto.c` | 表駆動の境界・異常系 (約 900 チェック、`NDEBUG` でも有効な CHECK マクロ): WS プレフィックス (payload 0/1/125/126/127/128/255/256/4000/64KiB+/32bit)、`ld_pkt_header` の長さ飽和、`ld_pkt_parse` (len<3、内側 len が 0〜2 / 短い / 長い)、button/knob (符号付き delta)/touch (start・move・end の 4 コマンド、0/65535 の端)、tick (ignore)、受信: ゼロ長フレーム、NULL コールバック、先頭ゴミ、ペイロード内/フレーム間の 0x82、最大長 255 の受信 (連続 2 フレーム)、1..N バイトの全チャンク分割と混在ストリームの全バイト位置での 2 分割 |
| `components/script/test/host_smoke.c` (21 チェック) | `script_vm.c`, `script_mods.c` | Berry VM をホストでビルドし ld/net モジュールをスタブ化。ロード、tick、`on_knob`/`on_button` 呼び出し、http+json+label/bg/redraw、mqtt/button/page/brightness/wol、混在引数、未定義関数、構文/実行時エラー、不正な色、無限ループの時間予算による中断と VM 再利用、file/os の遮断、README の例 |

## 3. カバレッジ (ホストテスト、2026-12-16 時点)

| ファイル | 行 | 行率 | 分岐 | 分岐率 |
|---|---|---|---|---|
| components/loupedeck/ld_proto.c | 79 / 80 | 98% | 29 / 30 | 96% |
| components/script/script_mods.c | 124 / 141 | 87% | 61 / 122 | 50% |
| components/script/script_vm.c | 100 / 123 | 81% | 52 / 77 | 67% |
| **合計 (計測対象)** | **303 / 344** | **88.1%** | **142 / 229** | **62%** |

行カバレッジの下限ゲートは 88% (上表の合計 88.1% の切り捨て)。

注意:

- この数値は「ホストでビルドできる 3 ファイル」のみの値。ファームウェア全体 (約 4,500 行) から見ると計測対象は一部で、下表のモジュールは 0% (計測外) である。
- 未カバーの主な箇所: `ld_proto.c` は到達不能な防御分岐 1 行 (`ld_rx_feed` の `c == 0`) のみ。`script_vm.c` の include/ロード失敗や例外経路、`script_mods.c` の引数検証エラー分岐。`script_mods.c` の分岐率が低いのは引数検証の異常系が未テストなため。
- Berry 本体 (vendored) は計測対象外。

## 4. 自動テストが無いモジュール

| モジュール | 規模 | 内容 | ホストでのテスト方法の案 |
|---|---|---|---|
| `components/config` (config.c) | 707 行 | JSON 設定の検証/保存/読込、色・アイコン・ラベル位置のパース、ページ/キー参照 | 最優先。cJSON をホストでビルドし `config_validate` / `config_parse_color` / `config_label_*` を表駆動テスト。LittleFS 部分 (`save_text_atomic`, `load_file`) は tmpdir への薄い抽象化で差し替え |
| `components/actions` (actions.c, act_http/mqtt/wol/page/script) | 約 460 行 | アクション種別のディスパッチ | 各 act_* をスタブ (esp_http_client, mqtt, socket) に差し替えて、設定 JSON から呼び出し引数を検証。WoL のマジックパケット生成は純粋関数として単体テスト可能 |
| `components/render` (render.c) | 233 行 | LVGL v9 でキーラベル描画 | LVGL をホスト (ヘッドレス ARGB バッファ) でビルドし、ゴールデン画像と比較 |
| `components/webui` (webui.c, www/index.html) | 509 行 | HTTP API と UI | ハンドラの JSON 入出力を esp_http_server スタブ越しにテスト。フロントは別途 JS の lint/ブラウザテスト |
| `components/netif_eth` (netif_eth.c) | 115 行 | Ethernet/mDNS 初期化 | ハードウェア依存が強く、ESP-IDF の QEMU/実機 (Unity on target) での起動テスト。ホストではロジックが薄いため優先度低 |
| `components/loupedeck/loupedeck.c` (USB 層) | 545 行 | CDC-ACM 接続、送受信、再接続、描画転送 | USB ホストスタックをインターフェース化 (送受信関数ポインタ) し、`ld_proto` と組み合わせてファームの状態遷移をモック USB で検証。実機は Loupedeck 接続の手動/HIL テスト |
| `components/script/script_task.c` | 524 行 | スクリプト実行タスク、キュー、スーパーバイザ (再起動・タイムアウト) | FreeRTOS を POSIX シミュレータ (FreeRTOS POSIX port) 上でビルドし、キュー/タイムアウト/再起動を検証 |
| `components/script/script_host_esp.c` | 184 行 | ESP-IDF 実装のホストフック (http/mqtt/wol 等) | `script_host.h` の差し替えで既にスタブ化されている。実体側は actions と同様に下位 API スタブで検証 |
| `components/script/script_store.c` | 116 行 | スクリプトの保存/読込 | tmpdir を使うホストビルドでファイル I/O をテスト (config の永続化層と共通化可) |
| `main/main.c` | 230 行 | 初期化順序、イベント配線 | 統合テスト (QEMU または実機) での起動スモーク。ホストでは困難 |
| ファームウェア統合 | - | 実機での USB/Ethernet/LCD の E2E | 実機 (HIL)。現状は手動確認のみ |

## 5. 今後の推奨 (優先順)

1. `config` のホストテスト (最大かつ純粋なロジック、バグの影響が大きい)。
2. `script_mods` の引数検証異常系 (`ld_proto` の異常系は追加済み、カバレッジ閾値ゲートは導入済み。向上したら `LD_COV_MIN_LINE` を引き上げる)。
3. `render` のゴールデン画像テスト、`actions` のスタブテスト。
