# テストと品質保証

最終更新: 2026-12-16 (計測は `scripts/host_coverage.sh`、gcovr 8.9 / gcc)

## 1. 品質ゲート (CI)

| ゲート | 内容 |
|---|---|
| ファームウェアビルド | ESP-IDF v5.4.1 / esp32p4。自前コンポーネント (main, loupedeck, netif_eth, config, actions, render, webui, script) は `-Wall -Wextra -Werror` (`cmake/ld_strict.cmake`)。Berry 本体・LVGL・managed components は対象外 |
| 警告 grep (安全網) | ビルドログに自前ソースパスの `warning:` があれば失敗 |
| ホストテスト | 全て `-Wall -Wextra -Werror`。`--coverage` でカバレッジを計測し、`$GITHUB_STEP_SUMMARY` に表示、HTML を artifact (`coverage-html`) に保存。閾値ゲートはまだ無し |

ローカル実行:

```sh
components/loupedeck/test/run_host_test.sh      # プロトコルテスト
components/script/test/run_host_test.sh         # Berry スモークテスト
scripts/host_coverage.sh [出力先]               # 両方 + gcovr (pip install gcovr)
```

## 2. 既存テストの内容

| テスト | 対象 | 内容 |
|---|---|---|
| `components/loupedeck/test/test_proto.c` | `ld_proto.c` | 分割受信とゴミバイトを含むフレーム再構成、ノブ/タッチのデコード、WebSocket プレフィックス (短/長)、パケットヘッダ生成。assert ベースの 1 本の統合テスト (約 19 行) |
| `components/script/test/host_smoke.c` (21 チェック) | `script_vm.c`, `script_mods.c` | Berry VM をホストでビルドし ld/net モジュールをスタブ化。ロード、tick、`on_knob`/`on_button` 呼び出し、http+json+label/bg/redraw、mqtt/button/page/brightness/wol、混在引数、未定義関数、構文/実行時エラー、不正な色、無限ループの時間予算による中断と VM 再利用、file/os の遮断、README の例 |

## 3. カバレッジ (ホストテスト、2026-12-16 時点)

| ファイル | 行 | 行率 | 分岐 | 分岐率 |
|---|---|---|---|---|
| components/loupedeck/ld_proto.c | 70 / 80 | 87% | 21 / 30 | 70% |
| components/script/script_mods.c | 124 / 141 | 87% | 61 / 122 | 50% |
| components/script/script_vm.c | 100 / 123 | 81% | 52 / 77 | 67% |
| **合計 (計測対象)** | **294 / 344** | **85%** | **134 / 229** | **58%** |

注意:

- この数値は「ホストでビルドできる 3 ファイル」のみの値。ファームウェア全体 (約 4,500 行) から見ると計測対象は一部で、下表のモジュールは 0% (計測外) である。
- 未カバーの主な箇所: `ld_proto.c` のエラー/境界ケース (不正長・不正フレーム)、`script_vm.c` の include/ロード失敗や例外経路、`script_mods.c` の引数検証エラー分岐。分岐率が低いのは引数検証の異常系が未テストなため。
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
2. `ld_proto` の異常系追加 (分岐率 70% の底上げ) と `script_mods` の引数検証異常系。
3. カバレッジ閾値ゲートの導入 (現状値を下限にして後退を防ぐ)。
4. `render` のゴールデン画像テスト、`actions` のスタブテスト。

## 6. 堅牢化 (`fix/hardening`) で追加したホストテスト

`scripts/host_tests_hardening.sh` (CI の `host-tests` ジョブで `SANITIZE=1` = ASan+UBSan、`-Wall -Wextra -Werror` で実行。cJSON は ESP-IDF 同梱版、無ければ `libcjson-dev`)。

| テスト | 対象 | 内容 |
|---|---|---|
| `components/config/test/test_config.c` (約 360 チェック) | `config_validate.c` (config.c から純粋部分を分離), `script_store.c` の `script_name_valid` | `config_parse_color`、アイコン名/スクリプト名の規則 (境界 32/33 文字、パストラバーサル、非 ASCII、二重拡張子)、ラベルサイズ/位置パーサ、`config_validate` の表駆動 (範囲/重複 index/型/長さ/ページ数 16・17/アクションバリデータ経由のエラー接頭辞/err バッファ切り詰め)、JSON ネスト深さ事前チェック (文字列/エスケープ、閉じ括弧の過不足、100 万段の反復走査) と `config_json_parse_limited` |
| `components/webui/test/test_webui_util.c` (約 70 チェック) | `webui_util.c` | 有界ボディリーダ (連続タイムアウト上限と進捗でのリセット、全体期限によるスローロリス打ち切り、途中切断、over-delivery、sink ストリーミング/失敗)、CSRF ガード (ヘッダ必須、Origin と Host の一致/不一致/`null`/ポート違い/サフィックス偽装)、TTF 構造チェック (マジック、テーブル数、オフセット+長さのオーバーフロー、必須テーブル、段階的な読み込み要求) |

未テスト (実機/ESP-IDF が必要): `config.c` の LittleFS 経路 (`.bad` 退避、マウント失敗のデグレード、空パーティション判定、format)、`webui.c` ハンドラ本体 (ヘッダ取得、408/403/504 応答)、`actions.c` の有界待ちジョブ (参照カウント)、`loupedeck.c` の ack 厳密一致と再接続。
