# テストと品質保証

最終更新: 2026-12-16 (計測は `scripts/host_coverage.sh`、gcovr 8.9 / gcc)

## 1. 品質ゲート (CI)

| ゲート | 内容 |
|---|---|
| ファームウェアビルド | ESP-IDF v6.0.1 / esp32p4。自前コンポーネント (main, loupedeck, netif_eth, storage, config, crashlog, actions, render, webui, script, auth, pclink, services, spotify, backup) は `-Wall -Wextra -Werror` に加え `-Werror=deprecated-declarations -Werror=unused-function -Werror=unused-variable -Werror=unused-but-set-variable` (`cmake/ld_strict.cmake`)。Berry 本体・LVGL・managed components は対象外 |
| 警告 grep (安全網) | ビルドログに自前ソースパスの `warning:` があれば失敗 |
| ホストテスト | 全て `-Wall -Wextra -Werror`。`--coverage` でカバレッジを計測し、`$GITHUB_STEP_SUMMARY` に表示、HTML を artifact (`coverage-html`) に保存。**行カバレッジ閾値ゲート**: 合計が `LD_COV_MIN_LINE` (既定 92%) 未満なら失敗 (`scripts/host_coverage.sh`)。向上したら値を引き上げ、通すために下げない |
| 作業時チェック (`pr-checks`) | プルリク本文の「作業時チェック」に、`CLAUDE.md` の10個の問いへの答えがそろっていなければ失敗 (`scripts/pr_checks.py`)。下書きの間は警告だけ |
| 依存ロック artifact | CI が解決した `dependencies.lock` を artifact `dependencies-lock` として保存 |

### -Werror の正確な範囲

ESP-IDF は既定で `-Wno-error=unused-function` / `-Wno-error=unused-variable` / `-Wno-error=unused-but-set-variable` / `-Wno-error=deprecated-declarations` を全コンポーネントに付ける。個別の `-Wno-error=X` は一般の `-Werror` より優先されるため、`-Wall -Wextra -Werror` を足すだけではこの 4 種類は **エラーにならない** (警告のまま通る)。そのため `ld_strict.cmake` で `-Werror=<同名>` を明示し、IDF の既定より後ろに出力されるようにしている。`build/compile_commands.json` の実コマンドラインで `-Werror=...` が `-Wno-error=...` より後ろに出ること、および未使用 static 関数を 1 つ追加するとビルドが失敗することを確認済み。

その他の IDF 既定 (`-Wno-unused-parameter -Wno-sign-compare -Wno-enum-conversion`) は残っている。ホストテストは IDF を経由しないため `-Wall -Wextra -Werror` がそのまま効く。

### 依存の固定 (再現性)

managed component は全て `idf_component.yml` で CI が解決した版に `~x.y.z` (パッチ範囲) で固定している (2026-12-18 時点、ESP-IDF v6.0.1 の CI で解決):

| 依存 | 固定 |
|---|---|
| espressif/cjson | ~1.7.19 (解決: 1.7.19~2) — IDF v6 で組み込み `json` が削除されたため追加 |
| espressif/mqtt | ~1.2.0 (解決: 1.2.0) — IDF v6 でレジストリへ移動 |
| espressif/usb | ~1.7.0 (解決: 1.7.0) — IDF v6 でレジストリへ移動 |
| espressif/ip101 | ~1.0.0 (解決: 1.0.0) — IDF v6 で PHY ドライバが esp-eth-drivers へ移動 |
| espressif/mdns | ~1.16.0 (解決: 1.16.1) |
| espressif/usb_host_cdc_acm | ~2.4.1 (解決: 2.4.1) |
| joltwallet/littlefs | ~1.23.4 (解決: 1.23.4) |
| lvgl/lvgl | ~9.2.2 (解決: 9.2.2) |
| espressif/esp_jpeg | ~1.3.0 (解決: CI の dependencies-lock で確認) — ジャケットの JPEG デコード (`esp_jpeg_decode()` / `esp_jpeg_get_image_info()` は 1.3.0 以降) |

`dependencies.lock` は `.gitignore` のままにしている。開発サンドボックスからコンポーネントレジストリに到達できず、ロックを生成・検証できないため。代わりに (1) 上記の `~` 固定で解決範囲を狭め、(2) CI が実際に解決したロックを artifact `dependencies-lock` に保存する。更新するときは CI の artifact で版を確認して `idf_component.yml` と本表を同時に更新する。

ローカル実行:

```sh
components/loupedeck/test/run_host_test.sh      # プロトコルテスト
components/script/test/run_host_test.sh         # Berry スモークテスト
gcc -Icomponents/render/include components/render/test/test_ttf_check.c components/render/render_ttf.c -o /tmp/t && /tmp/t   # TTF 検証
components/render/test/run_host_test.sh          # ラベルの純粋ヘルパ (render_text.c: 描画できない文字の除去、文字の大きさと折り返し、長い名前の流し方)
components/backup/test/run_host_test.sh        # 設定バックアップ (base64、連携情報の封筒、AES-256-GCM の既知解、改ざん検出)。docs/BACKUP.md
components/pclink/test/run_host_test.sh         # PC エージェントとの接続 (暗号、WebSocket、プロトコル、ペアリング記録)
components/ipscreen/test/run_host_test.sh       # 本体の IP アドレスの画面 (開閉の判定、キーごとの表示)
python3 scripts/check_label_font.py managed_components/lvgl__lvgl/src/font   # Web UI が使うラベルの文字の幅が、ファームウェアのフォントと同じか (ビルドの後)
scripts/host_tests_hardening.sh                 # storage / crashlog / config / web UI / auth / services / spotify / render / backup / ipscreen の各テスト
scripts/host_coverage.sh [出力先]               # カバレッジ付きの一式 + gcovr (pip install gcovr)。storage と crashlog は含まない
```

## 2. 既存テストの内容

| テスト | 対象 | 内容 |
|---|---|---|
| `components/loupedeck/test/test_proto.c` | `ld_proto.c` | 表駆動の境界・異常系 (約 1000 チェック、`NDEBUG` でも有効な CHECK マクロ): ダイヤル横画面の座標 (`ld_side_slot` 全 ID と範囲外)・バー長 (`ld_bar_fill` の丸め/クランプ/NaN/逆順範囲)・値の整形 (`ld_format_value`)、 WS プレフィックス (payload 0/1/125/126/127/128/255/256/4000/64KiB+/32bit)、`ld_pkt_header` の長さ飽和、`ld_pkt_parse` (len<3、内側 len が 0〜2 / 短い / 長い)、button/knob (符号付き delta)/touch (start・move・end の 4 コマンド、0/65535 の端)、tick (ignore)、受信: ゼロ長フレーム、NULL コールバック、先頭ゴミ、ペイロード内/フレーム間の 0x82、最大長 255 の受信 (連続 2 フレーム)、1..N バイトの全チャンク分割と混在ストリームの全バイト位置での 2 分割 |
| `components/script/test/host_smoke.c` | `script_vm.c`, `script_mods.c`, `script_data.c` | Berry VM をホストでビルドし ld/net モジュールをスタブ化。ロード、tick、`on_knob`/`on_button` 呼び出し、http+json+label/bg/redraw、mqtt/button/page/brightness/wol、混在引数、未定義関数、構文/実行時エラー、不正な色、無限ループの時間予算による中断と VM 再利用、file/os の遮断、README の例、`ld.save`/`ld.load` の往復・上限・エラーと `script-data.json` の形 |
| `components/script/test/host_hardening.c` | `script_vm.c`, `script_mods.c`, `script_alloc.c`, `script_logbuf.c`, `script_safe.c` | 悪性/壊れたスクリプトを実 Berry VM + 実アロケータ (上限・スタックガード) で実行。**firmware と同じ 32KB の pthread スタック** (ガードページ付き、使用量の最大値を測定) と、ASan+UBSan (リーク検出込み) の両方。内容: `ld.include` の自己/相互再帰、`tostring` の自己/相互再帰、深くネストしたデータの `str`/`json.dump`/`==`、深い `json.load` 入力 (45 段/10 万段/32 段境界)、上限までのメモリ増加 (list/文字列倍々/map) と回復、ld/net 全関数の引数不足・型違い (古いスタック値がホストに届かないこと)、**`try/except` で握り潰す無限ループ (spin2) の強制停止** (通常/`ld.include` 内/`tostring` 内/読み込み中、停止後のヒープ解放)、`deinit` のある VM の破棄、コンパイラの深いネスト、5000 バイトの引数。加えてアロケータ (上限・失敗した realloc)、ログリング (再起動後の `since` > head)、セーフモード状態遷移の単体テスト |
| `components/auth/test/test_auth.c` (約 400 チェック) | `auth_core.c`, `auth_store.c`, `auth_reset.c` | 認証 (REQ-0113, 0636〜0642)。暗号バックエンドはホスト用 (`auth_crypto_host.c`) で、SHA-256 / PBKDF2 (RFC 7914 他と 100,000 回の値) を既知ベクタで確認。パスワード規則 (11/12/128/129 文字、スペース・非 ASCII・制御文字、複雑さ無検査)、設定・検証・物理リセット (トークン保持)、レコードの直列化と 25 種超の壊れた入力 (チェックサム、重複 ID、反復回数の範囲、名前の UTF-8 など。対象は無変更)、平文が含まれないこと、セッション (期限・最長寿命・ログアウト・LRU 追い出し・パスワード変更で全破棄)、トークン (発行・最終使用・無効化・満杯)、バックオフ (指数・上限・IP 別/全体・リセット・忘却、攻撃者が失敗を続けてもログイン済み IP は待たされない・信頼 IP 表の上限と物理リセットでの消去)、Cookie/Bearer の解析、リクエスト判定の全組み合わせ (未設定/設定済み/Bearer+Cookie の CSRF/session 限定/破損=fail closed)、保存 (tmp 作成失敗・rename 失敗でも旧ファイル無傷、破損・空・巨大ファイルは fail closed)、物理リセット状態機械 (60 秒窓・10 秒長押し・15 秒確認・取り消し・再接続)、セットアップコード (6 桁、欠落/誤り、5 回で入れ替え、累計 20 回で閉鎖・物理ボタン相当の解除・リセットで解除、設定後・リセット後の再生成、レコードに出ない)、PBKDF2 の起動時自己テスト関数 (ホスト実装に対して)、NVS 相当のバックエンドの保存と再読込 (書き込み失敗で旧レコード維持、破損・読み取りエラーは fail closed、バッファ不足は 0、最大サイズのレコードが収まる)。**「フォーマットで認証情報が消えない」はホストテストでは検証していない** (ソース検査と実機手順、下記) |
| `components/auth/test/test_auth_ops.c` | `auth_core.c` | 認証をオフにできる API の判定 (REQ-0020, REQ-0034)。オン・オフそれぞれで、セッション・トークン・間違ったトークン・期限切れの Cookie・資格情報なしの組み合わせと CSRF、他の区分が変わらないこと、パスワード未設定と破損では閉じること、パスワードの初期化で必須に戻ること。Host の判定は `test_webui_util.c` |
| `components/backup/test/test_backup.c` (約 120 チェック) + `components/webui/test/test_backup_ui.js`、`test_backup_flow.js` | `backup_core.c`、`www/index.html` のバックアップ関数 | 設定バックアップ (docs/BACKUP.md)。base64 (RFC 4648 ベクタ、末尾ビット・パディング位置・URL 文字の拒否)、パスフレーズ規則、連携情報 JSON の検査、AES-256-GCM のホスト用参照実装 (`aead_host.c`) を Python `cryptography` の既知解と照合、**別実装 (hashlib + AESGCM) が作った暗号化ファイルの復号**、salt / iv / ct / tag / iter の 1 文字改変は必ず拒否、不正な封筒 15 種、正しく認証されたが中身が不正な暗号文、往復と毎回異なる salt / iv。JS 側はファイルの全体検査 (形式・version・スクリプト/アイコンの名前とサイズ・重複・連携情報の形)、新しすぎる形式を本体が断った時に「ファームウェアを新しくしてから読み込み直してください」と出て何も書かないこと (REQ-0052) と base64 / ファイル名 / パスフレーズ規則、画面の流れ (初期設定で動いている時のバックアップで先に聞くこと、復元の順番、設定を置き換えられない時に何も書かないこと)。実機の PSA AES-GCM と PBKDF2 の所要時間は未検証 |
| `components/webui/test/test_auth_ui.js` | `www/index.html` のログイン画面のボタン | 押してから結果が返るまで押せず、何度押しても送信が 1 回であること、失敗と接続エラーの後にまた押せること、入力の誤りでは送信しないこと (ログインと初回設定)。押せないボタンの見た目の指定があり、ポインタを載せた時の指定に負けないこと (CSS の文字列の検査。実際の表示はブラウザで見る) |
| `components/ipscreen/test/test_ip_screen.c` (約 170 チェック) | `ip_screen.c` | 本体の IP アドレスの画面 (REQ-0036)。左端の丸ボタンの押下と離上が、長押しでもそのまま通ること、10 秒で離す前に開くこと、閉じる操作とその離上が何も実行しないこと、30 秒で閉じること、押したまま切断した時とパスワードの初期化が横取りした時に開かないこと、ほかのボタンの離上が届かなくても次の押下が動くこと、4 列と 5 列のキーの表示、IP アドレスがない時の 3 種類の案内、ホスト名の分割。タイマーと描画 (`ip_screen_ui.c`, `main.c`) とリンクの状態 (`netif_eth.c`) は実機で確認する |
| `components/webui/test/test_action_form.js`、`test_preview.js` | `www/index.html` のアクション入力フォームと、本体の絵 | アクションとダイヤルの設定が、フォームを通しても変わらないこと。割り当てたキーとノブのすべてに機能の名前が出ること、URL のパスや送る文字を出さないこと、割り当ての無い所に「＋」が付くこと (REQ-0054) |
| `components/webui/test/test_builtin_icons.js` | `www/icons.js`、`www/index.html` の内蔵アイコンの関数 | 内蔵アイコン (REQ-0040)。Web UI とファームウェアのアイコンの名前が同じであること、知らない名前・色でない値から HTML を作らないこと、設定に書く項目 |
| `components/webui/test/test_label_fit.js` (`label_fit_cli.c`) | `www/index.html` の `labelFit`・`drawLabel`・`builtinView` と `render_text.c` の `rt_fit` | ラベルの大きさと折り返し (REQ-0057)。約 6000 個のラベルで、Web UI とファームウェアの結果が同じこと、縁に隠れない範囲に入ること、計算にかかる時間 |
| `components/render/test/test_ttf_check.c` | `render_ttf.c` (`render_ttf_check`) | 最小の有効な TrueType (cmap format 4、loca 短形式) と、拒否ケースごとの細工ブロブ: sfnt ディレクトリ/テーブル範囲、CFF/OTTO、maxp numGlyphs、head indexToLocFormat、loca の長さ/単調性/glyf 超過、hhea/hmtx、cmap の encoding record・サブテーブル範囲・format 0/4/6/12 の内部カウントと glyphIdArray 到達範囲・グリフ ID 範囲。カーニングの表 (`GPOS`・`kern`) を写しの目次から外し、ほかは 1 バイトも変えないこと。ASan+UBSan 付きでも実行して確認 (CI は `-Wall -Wextra -Werror`)。アップロード経路は `render_font_probe` がこれを呼ぶ (旧 `webui_ttf_check` は重複のため削除) |

`script_task.c` (FreeRTOS キュー/タスク/NVS/esp_timer) を FreeRTOS POSIX port でテストすることはしていない: port には IDF の FreeRTOS ソース一式と config/actions/loupedeck/NVS/esp_timer のスタブが必要で、証明できることに対してコストが大きい。代わりに停止ロジックの本体 (予算超過 → `timeout_error` → 握り潰されたら強制停止して VM 破棄) を `script_vm.c` に置き、ホストで直接テストしている。`script_task.c` は `SCRIPT_VM_ABORTED` を受けて再読込/セーフモードにするだけの制御フローで、ファームウェアビルド (`-Werror`) と実機確認で担保する。

## 3. カバレッジ (ホストテスト、2026-12-17 時点)

| ファイル | 行 | 行率 | 分岐 | 分岐率 |
|---|---|---|---|---|
| components/loupedeck/ld_proto.c | 79 / 80 | 98% | 29 / 30 | 96% |
| components/script/script_alloc.c | 109 / 117 | 93% | 49 / 58 | 84% |
| components/script/script_logbuf.c | 26 / 26 | 100% | 7 / 8 | 87% |
| components/script/script_mods.c | 265 / 280 | 94% | 147 / 190 | 77% |
| components/script/script_safe.c | 46 / 46 | 100% | 41 / 46 | 89% |
| components/script/script_vm.c | 239 / 263 | 90% | 117 / 175 | 66% |
| **合計 (計測対象 = ゲートの対象)** | **764 / 812** | **94.1%** | **390 / 507** | **76.9%** |

`components/auth/` (auth_core.c / auth_store.c / auth_reset.c、行 97%) もゲートの集計対象に追加した (`auth_service.c` と `auth_crypto_esp.c` は ESP-IDF / FreeRTOS / mbedTLS 依存でホストに載せず、ファームウェアビルドと実機で担保)。

行カバレッジの下限ゲートは 92% (上表の合計 94.1% から余裕を見た値。集計の対象は `scripts/host_coverage.sh` の gcovr フィルタが決め、上表の 6 ファイルを測った時より広い)。

注意:

- 上表は 2026-12-17 時点の 6 ファイルのみの値。ファームウェア全体 (約 4,500 行) から見ると計測対象は一部で、下表のモジュールは 0% (計測外) である。
- 未カバーの主な箇所: `ld_proto.c` は到達不能な防御分岐 1 行 (`ld_rx_feed` の `c == 0`) のみ。`script_vm.c` の include/ロード失敗や例外経路、`script_mods.c` の引数検証エラー分岐。`script_mods.c` の分岐率が低いのは引数検証の異常系が未テストなため。
- Berry 本体 (vendored) は計測対象外。`config_validate.c` (横画面オーバーレイの引数検証・設定とオーバーレイの合成・`config_internal.h`) は 2026-12-18 からゲートの対象 (`script_store.c` は `script_name_valid` のためだけに取り込んでいるので集計から除外)。この時点の合計は 95.8% (1223/1276 行)。

## 4. 自動テストが無いモジュール

| モジュール | 規模 | 内容 | ホストでのテスト方法の案 |
|---|---|---|---|
| `components/config` (config.c) | - | 設定の保存/読込、オーバーレイ、ページ/キー参照 (検証とパースは `config_validate.c` に分離してテスト済み) | ファイル操作は `storage_fs.c` 経由なので、cJSON と FreeRTOS のスタブを足せば tmpdir でテストできる |
| `components/actions` (actions.c, act_http/mqtt/wol/page/script) | 約 460 行 | アクション種別のディスパッチ | 各 act_* をスタブ (esp_http_client, mqtt, socket) に差し替えて、設定 JSON から呼び出し引数を検証。WoL のマジックパケット生成は純粋関数として単体テスト可能 |
| `components/render` (render.c) | 233 行 | LVGL v9 でキーラベル描画 | LVGL をホスト (ヘッドレス ARGB バッファ) でビルドし、ゴールデン画像と比較 |
| `components/webui` (webui.c, www/index.html) | 509 行 | HTTP API と UI | ハンドラの JSON 入出力を esp_http_server スタブ越しにテスト。画面は `components/webui/test/` と `browser/` でテスト済み |
| `components/netif_eth` (netif_eth.c) | 115 行 | Ethernet/mDNS 初期化 | ハードウェア依存が強く、ESP-IDF の QEMU/実機 (Unity on target) での起動テスト。ホストではロジックが薄いため優先度低 |
| `components/loupedeck/loupedeck.c` (USB 層) | 545 行 | CDC-ACM 接続、送受信、再接続、描画転送 | USB ホストスタックをインターフェース化 (送受信関数ポインタ) し、`ld_proto` と組み合わせてファームの状態遷移をモック USB で検証。実機は Loupedeck 接続の手動/HIL テスト |
| `components/script/script_task.c` | 約 650 行 | スクリプト実行タスク、キュー、セーフモード (RTC_NOINIT + NVS)、`esp_restart` フォールバックの監視タイマー | 停止ロジックと状態遷移の純粋部分は `script_vm.c`/`script_safe.c`/`script_logbuf.c` に分離してホストでテスト済み。タスク/キュー/NVS の配線は FreeRTOS POSIX port + スタブ、または実機 |
| `components/script/script_host_esp.c` | 184 行 | ESP-IDF 実装のホストフック (http/mqtt/wol 等) | `script_host.h` の差し替えで既にスタブ化されている。実体側は actions と同様に下位 API スタブで検証 |
| `components/script/script_store.c` | 116 行 | スクリプトの保存/読込 | tmpdir を使うホストビルドでファイル I/O をテスト (config の永続化層と共通化可) |
| `main/main.c` | 230 行 | 初期化順序、イベント配線 | 統合テスト (QEMU または実機) での起動スモーク。ホストでは困難 |
| ファームウェア統合 | - | 実機での USB/Ethernet/LCD の E2E | 実機 (HIL)。現状は手動確認のみ |

## 5. 今後の推奨 (優先順)

1. `config.c` の表示用の読み出しのホストテスト (純粋な部分は `config_validate.c`、起動と保存は `test_keep_settings.c` でテスト済み)。
2. `script_mods` の引数検証異常系 (`host_hardening.c` で追加済み、`ld_proto` の異常系は追加済み、カバレッジ閾値ゲートは導入済み。向上したら `LD_COV_MIN_LINE` を引き上げる)。
3. `render` のゴールデン画像テスト、`actions` のスタブテスト。

## 6. 堅牢化 (`fix/hardening`) で追加したホストテスト

`scripts/host_tests_hardening.sh` (CI の `host-tests` ジョブで `SANITIZE=1` = ASan+UBSan、`-Wall -Wextra -Werror` で実行。cJSON は ESP-IDF 同梱版、無ければ `libcjson-dev`)。

| テスト | 対象 | 内容 |
|---|---|---|
| `components/config/test/test_config.c` | `config_validate.c` (config.c から純粋部分を分離), `script_store.c` の `script_name_valid` | `config_parse_color`、アイコン名/スクリプト名の規則 (境界 32/33 文字、パストラバーサル、非 ASCII、二重拡張子)、ラベルサイズ/位置/バーのパーサ、ダイヤル横画面 (ノブ項目の label/icon/bg/label_color/label_size/label_pos/bar、47/48 バイト、ノブ 0 は不可) を含む `config_validate` の表駆動 (範囲/重複 index/型/長さ/ページ数 16・17/アクションバリデータ経由のエラー接頭辞/err バッファ切り詰め)、初期設定 (`default_config.h`: 有効であること、全部のアイコンがファームウェアにあること、どのキーとダイヤルにもラベルと動作があること)、JSON ネスト深さ事前チェック (文字列/エスケープ、閉じ括弧の過不足、100 万段の反復走査) と `config_json_parse_limited`、保存した日時 (`saved_at`) の付け方。**ページボタン**: `button_color` の検証 (正常・大文字・`red`/`#fff`/`#` なし/数値/null・2 ページ目の不正値、旧 `buttons[]` が引き続き受理されること) と、純関数 `config_page_button_leds()` (ページ 1 つのみ、アクティブ全輝度・他は 25% 減光 (最低値保持)・ページ無しは消灯、`button_color` 省略時の既定パレット、9 ページ以上 (ボタンは 0..7 のみ)、ちょうど 8 ページ、スクリプトのオーバーレイ優先、黒で消灯、解除で復帰、ページ 0 件) |
| `components/config/test/test_script_data.c` | `script_datafile.c`, `script_data.c` | `script-data.json` がない・壊れている・読めない時の起動、`.bad` への写し、読めないファイルを上書きしないこと、メモリ不足を破損と取り違えないこと、書き込みタスクがない時に保存を断ること、値が変わった時だけ書くこと、失敗後のやり直し、全消去で値が戻らないことと、消せなかったファイルを上書きしないこと |
| `components/crashlog/test/test_crash.c` | `crash_report.c` | どの再起動を記録するか、壊れた RTC メモリでも安全なこと、報告に必要な項目が全て入ること、最大の報告が収まること、直前の操作とログの順序、同じ場所で落ち続ける時に記録を増やさない判定 |
| `components/auth/test/test_auth_service.c` | `auth_service.c`, `auth_screen.c` | NVS に保存できない時 (REQ-0055) の、パスワード・API トークン・API の認証の変更と物理リセットの結果。どれも断られて元のままで、再起動しても同じこと、物理リセットの結果が画面の文に出ること、API の認証を必須に戻した時だけは今すぐ効き、保存できるまで「保存できていない」と分かること。カバレッジの集計には入れない |
| `components/config/test/test_format.c` | `config_format.c` | 設定の形式の番号の読み取り (番号なしは 1、番号でない値)、古い形式から 1 つずつ順に変換すること、変換の失敗、新しすぎる形式を変えないことと、断る時の文 |
| `components/webui/test/test_place.js` | `www/place.js` | ファームウェアの操作とモードが一覧に全部あること、置ける場所の決まり、置く・動かす・入れ替える・まとめて動かす時に何も失わず枠の外へ出ないこと、保存していない変更の一覧、本体が受け付けない項目を送る前に見つけること (REQ-0070, REQ-0071) |
| `components/webui/test/browser/` (`.github/workflows/webui-browser.yml`) | Web UI の画面全体 | 本物の Chrome と Safari で、本体と同じ配り方 (http、ほかの所からの読み込みは全部拒否) のページを開き、3 つの画面とその中の全部の部分が開いて中身が出ること、狭い幅で横にはみ出さないこと。一覧からキーとノブへ引いて置く、入れ替える、別のページへ動かす、まとめて置く、まとめて動かす、押すだけで置く、足りない項目で保存が止まる、の各操作 (REQ-0070, REQ-0071) と、固定のプレイリストの登録 (REQ-0072)。指での操作は Chrome だけ (Safari の試験の仕組みは、Mac では指を送れない)。絵は CI の成果物に残る。API は代わりの物 (`device.js`) が答えるので、本体との通信は確かめていない。Spotify の操作の一覧は `components/spotify/test/describe_cli.c` がファームウェアの表と照らす |
| `components/webui/test/test_pc_format_ui.js` | `www/index.html` の `pcMsg`・`pcLoad` と全消去 | PC アプリとの連携の状態がファームウェアの全部の状態で読めること、解除の前に相手の名前と残るものを見せて確かめること、保存できなかったことが「連携」タブに残り、もう一度解除できること。全消去は「全消去」と入力するまで送らないこと、消えるもの・残るものの一覧、途中の失敗を伝えること、バックアップ・復元と同時に動かないこと (REQ-0055)。小さい代用品で動かすので、実際のブラウザの表示は含まない |
| `components/webui/test/test_storage_msg.js` | `www/index.html` の `storageMsg`・`nvsMsg`・`linkMsg` | 古い形式と壊れた設定の案内を取り違えないこと。内蔵フラッシュに保存できない間だけ、画面の上と「連携」タブに、そのことが出ること。断った時の文が、どれも同じ案内で終わり、文を運ぶ場所に収まること。セーフモードを終えられない時の文が、理由と合うこと |
| `components/config/test/test_keep_settings.c` | `config.c` の起動と保存、`script_store.c` の `script_store_seed` | カードを一時フォルダに見立て、通常ビルドと `CONFIG_LDP_TEST_DEFAULTS` の両方で、起動し直しても変えた設定が初期設定に置き換わらないこと、不正と判定された設定を変えずに残し、受け付けるファームウェアで元に戻ること、保存した時だけ置き換わり `.bad` に残ること、`.bad` に写せない時、内蔵フラッシュから写せない時、古い形式を控えてから変換すること、変換を書けない時 (書く途中でカードが壊れた時を含む)、大きさの上限が読み込み・保存・バックアップ・復元・検証でそろっていること、復元の前に保存できるかを確かめる `config_prepare_save` が何も置き換えないこと、新しすぎる形式 (書きかけの `config.json.tmp` も) を見つけて何も変えずに断ること、動いている間に受け取った新しすぎる設定 (履歴からの復元も) を断って今の設定を変えないこと、テストスクリプトが既存の `main.be` を上書きしないこと。カバレッジの集計には入れない |
| `components/nvskeep/test/test_nvs_keep.c` | `nvs_keep.c`, `nvs_save.c` | ESP-IDF の NVS ライブラリの実物を、RAM 上のフラッシュで動かす (CI の `firmware` ジョブ。手元では `IDF_PATH` が要る)。空きページのない NVS を直しても全部の型の値が残ること、書き込みと消去のどこで電源が切れても (次の起動でもう一度切れても)、書き込み・消去・読み取り・メモリの確保のどこで失敗しても、書いた値が化けても、値を失わず、フラッシュが直れば元どおり書けること、修理の途中で以前のファームウェアを使った時に、そこで登録した値を古い控えで上書きしないこと、控えの領域がない時と入りきらない時は NVS を変えずに読むだけにすること、控えが残らないこと、変更できない時だけ `nvs_keep_read_only()` が真になること。複数の値の保存 (`nvs_keep_save()`) が、書き込み・消去・読み取り・メモリの確保のどこで失敗しても (1 回だけ、離れた 2 か所、不規則に何度も、しばらく、次の起動の後までずっと)、どこで電源が切れても、失敗と返した時はその場でも再起動の後も全部が元の値 (確定の途中で書けも読めもしなくなる時は、再起動の前に直る場合だけを確かめる。直らない場合は保証がない。README の「まだ足りない所」)、成功と返した時は全部が新しい値になること、保存に入っていない登録がいつも読めること、フラッシュが直れば再起動しなくてもまた保存できること、壊れた値は置き換えられること、途中で以前のファームウェアを使った時に、そこで登録した値を残すこと |
| `components/upgrade/test/test_upgrade.c` | `upgrade.c` | 古いリリースだけを断ること (REQ-0051)。リリースの番号の順番 (`rc` と正式なリリース、10 以上の数)、開発中のビルドは比べず番号も残さないこと、新しいリリースの時だけ NVS に書くこと、番号を読めない・書けない・意味が分からない時 |
| `scripts/check_flash_layout.py` | `partitions.csv`、`build/flasher_args.json` | NVS・littlefs・`nvs_keep` の位置が変わっていないこと、`idf.py flash` が書く範囲がそこに重ならないこと (後者は CI の `firmware` ジョブ) |
| `components/config/test/test_history.c` | `config_history.c` | 世代の追加・番号・並び順・日時、上限を超えた分と上限を下げた時の削除、履歴でないファイルを消さないこと、番号の上限、最新の世代と同じ内容は増やさないこと |
| `components/storage/test/test_storage.c` | `storage_fs.c`, `sd_message.c` | FatFs と同じく同期するまでファイルの大きさが 0 のままになるラッパーで、ファイルの置き換えとその復旧を途中のどこで止めても、最後の復旧後に旧版か新版の完全なファイルが残ること。空きが足りない時とカードが途中で壊れた時に旧版か新版が残ること (ファイルを開く途中で中身だけが消えた時、書きかけのファイルを消せない時を含む)。途中で失敗した書き込みを元に戻す時 (`storage_undo_write`) も、どこで止めても旧版か新版の完全なファイルが残ること。コピーとフォルダ削除の失敗。SD カードなし/読めない時と、ファームウェアが古い時のキー画像: どのキーに文字が出るか (4x3 と 5x3)、バッファ外に書かないこと、文字を置けないグリッド |
| `components/webui/test/test_webui_util.c` (約 45 チェック) | `webui_util.c` | 有界ボディリーダ (連続タイムアウト上限と進捗でのリセット、全体期限によるスローロリス打ち切り、途中切断、over-delivery、sink ストリーミング/失敗)、CSRF ガード (ヘッダ必須、Origin と Host の一致/不一致/`null`/ポート違い/サフィックス偽装)、TTF 構造チェック (マジック、テーブル数、オフセット+長さのオーバーフロー、必須テーブル、段階的な読み込み要求) |
| `components/services/test/test_svc_core.c` (約 560 チェック) | `svc_core.c` | レジストリ (登録/重複/満杯/定義検査)、パラメータ・アクション・ダイヤル設定の検証表 (未知キー、範囲、enum、URI/URI リスト、モードの重複・個数)、`/api/services` 用の JSON 生成、ダイヤル状態機械 (DELTA の合成と間引き、SELECT の候補の輪と取り消し、選ぶたびの一覧の読み込み、組になるモード、押し込みでの確定・失敗した時のやり直し・モード送り・`press` のアクションへの譲り、32bit 時刻の折り返し)、ダイヤルの入力の順番待ち (合算、順序、満杯、決める間の押し込みを捨てる)、UTF-8 の切り詰めとラベル、OAuth/PKCE ヘルパ (RFC 7636 付録 B、base64url、認可 URL/フォーム、貼り付け入力の解析) |
| `components/services/test/test_svc_img_core.c` (約 65 チェック) | `svc_img_core.c` | ジャケット URL の検査 (https のみ、長さ、空白・引用符)、JPEG デコード縮小率の選択、全体を収める箱型縮小 (一様色、平均、拡大、横長 / 縦長の余白、1 画素幅の細長い画像)、キャッシュキーと LRU (空き優先、カウンタの折り返し)、角の丸め、取得を待つ列 (選んでいる候補が先、通り過ぎた候補を捨てる、満杯の時) |
| `components/services/test/test_svc_img_card.c` (約 35 チェック) | `svc_img_card.c` | カードの画像のファイル: 作る、読み書き、消す、短い・壊れた・途中で切れたファイル、空きの少ないカード、期限、替える場所の選び方 |
| `components/services/test/test_svc_img.c` (約 20 チェック) | `svc_img.c` | 画像の寿命: 取得は 1 回だけ、電源を入れ直した後は通信なしでカードから出す、30 日で消える (動いている間も、誰も画像を使わない時も。時計が合う前は消さず、待っている画像の取得が先)、取得やファイル作成の途中で連携を解除しても何も残らない、連携し直すと取得が戻る。タスク・時計・通信・暗号・JPEG は代わりの部品 (`stubs_img/`) |
| `components/spotify/test/test_spotify_view_core.c` (約 170 チェック) | `spotify_view_core.c` | コントロールキーのアイコン選択と状態の色、キャプション、曲リストのレイアウト・ページ送り、トラック一覧 JSON、選べる曲の一覧の読み足し・上限・取得できない時、URL と `offset.uri` の本文、ポーリングの間隔 / 失敗時の延長 / `Retry-After` / 操作後の追加ポーリング |
| `components/spotify/test/test_spotify_core.c` (約 180 チェック) | `spotify_core.c` | URI / URL の正規化 (各形式・クエリ・地域・旧形式・不正 ID)、op / モードのスキーマ表の整合、音量・リピート・シークの計算、リクエスト本文、`GET /me/player` / プレイリスト / デバイスの JSON 解析 (null、エピソード、UTF-8 切り詰め)、デバイス検索。`host_coverage.sh` の対象にも含まれる |

未テスト (実機/ESP-IDF が必要): `services.c` / `svc_task.c` / `svc_img.c` の JPEG デコードと暗号 / `spotify.c` (ポーリングタスク、曲リストの通信) / `render.c` の `render_key_face` (内蔵アイコン、ジャケット、キャプションの LVGL 描画) と横の画面のジャケット (NVS・PSA・`esp_http_client`・トークン更新・サービスタスクと側画面の描画・実際の Spotify との通信。ビルドは CI)、`crash_panic.c` (panic 中の写し取り)、`crashlog.c` の NVS と SD への保存、`config.c` のうち `config.json` を読めない時 (カードの読み取りエラー) の RAM 運用、既定に戻す、全消去、`flash_migrate.c`、`storage.c` のマウントと抜けの検知、`webui.c` ハンドラ本体 (ヘッダ取得、408/403/504 応答)、`actions.c` の有界待ちジョブ (参照カウント)、`loupedeck.c` の ack 厳密一致と再接続。

## 7. 認証: ホストテストで検証できないこと

* **全 Web ハンドラに認証ガードがある**: CI の `scripts/check_auth_guards.sh` が `components/webui/webui.c` の `h_*` ハンドラ (公開の `h_index` / `h_health` / `h_auth_status` を除く) の先頭に `AUTH_GUARD` / `AUTH_GUARD_POLICY` があることを検査する (`/api/pc*` など後から足した経路の付け忘れ防止)。認証をオフにできる `AUTH_GUARD_OPERATION` を使えるのは `h_state` と `h_press` だけであることも検査する。
* **フォーマットで認証情報が消えない (REQ-0109 / 0638)**: CI の `scripts/check_auth_storage.sh` (`host-tests` ジョブ) が、`components/config` と `h_storage_format` が NVS の API・`"auth"` 名前空間を参照しないこと、NVS を全部消す API をどこも使わないこと、フラッシュを直接書く・消すのが `components/nvskeep` だけであることをソース検査する。実機の手順: パスワード設定と API トークン発行 → `POST /api/storage/format` (`{"confirm":"FORMAT"}`) → 再起動 → 旧パスワードでログインでき、トークンが有効で、未認証の `POST /api/auth/setup` が 409。
* **実機の PBKDF2 (mbedTLS) と乱数**: 起動時自己テスト (`auth_crypto_selftest()`、失敗すると AUTH_CORRUPT) に任せる。起動ログに `PBKDF2 self-test FAILED` / `RNG seeding failed` が出ないこと。乱数の統計検査は未実施 (docs/AUTH.md §6)。
* **NVS に空きページがない時**: 先に `nvs` の領域を読み出して控える。`nvs_partition_gen.py` で 0x7000 の大きさの NVS を 6 ページ目まで埋めて作り、先頭の 0x6000 だけを `nvs` に書き込んで起動する。ログに `NVS had no free page: repaired` が出て、入れた値が残り、`nvs_keep` が空 (0xff) になること。
* **NVS に保存できない時の表示 (REQ-0055)**: 上の手順のうち、古いパーティション表 (`nvs_keep` のないもの) を書き込むと、直せずに読むだけになる。Web UI の上に「内蔵フラッシュに書き込めない」と、「再起動すると、直すことをもう一度試します。直らなければ、ファームウェアを書き直してください。」が出ること、パスワードの変更が「再起動で直らなければ、ファームウェアを書き直してください。」と続くエラーになって元のパスワードでログインできること、物理リセットで `RESET FAILED / RESTART / STILL FAILS? / REFLASH` が 4 つのキーに収まって読めること、その後も元のパスワードでログインできること。
* **PC アプリとの連携の解除と全消去 (REQ-0055)**: 実機で、先にバックアップを取ってから行う。PC とペアリングしていれば、「連携」タブに相手の名前と状態が出て、「PC アプリとの連携を解除」で消え、再起動しても戻らないこと。「本体の設定」の「最初の状態に戻す」の「全消去」は、「全消去」と入力するまで押せず、押すと初期設定に戻ること。パスワード・API トークン・サービスの連携・落ちた記録の一覧が残り、バックアップから元に戻せること。
* **古いファームウェアを止める (REQ-0051)**: 手元だけのタグ (`v0.0.1`、`v0.0.2`。push しない) を別々のコミットに付け、それぞれを `idf.py fullclean` してからビルドする (出力の `version:` がタグと同じこと)。`v0.0.2`、`v0.0.1` の順に書き込むと、キーに「新しいファームウェアを書き込んでください」と出て、Web UI につながらず、ログに両方の番号が出ること。`v0.0.2` を書き込み直すと、設定・パスワード・連携がそのまま使えること。その間に開発中のビルドを書き込んでも止まらないこと。別に、PC で `config.json` の `format` を 99 に書き換えたカードを挿すと同じ表示になり、`config.json` が変わらず、番号を戻すと元の設定で動くこと。終わったら手元のタグを消す (本体に残る番号は、本当のリリースより小さいので影響しない)。本当のリリースを動かしたことのある本体では、手元のタグは使わず (大きい番号を残すと、本当のリリースが止まる)、本当のリリース 2 つで確かめる。
* **NVS の形式が新しすぎる時 (REQ-0051)**: 先に `nvs` の領域を読み出して控える。その写しの先頭ページ (全部 `0xff` なら、使われている最初のページ) のバイト 8 (形式の番号) を `0xfd` にし、バイト 28〜31 に `zlib.crc32(ページ[4:28], 0xffffffff)` をリトルエンディアンで書いて、本体に書き込む。キーに「新しいファームウェアを書き込んでください」と出て、もう一度読み出した `nvs` が書き込んだものと同じこと。控えを書き戻すと、パスワード・連携がそのまま使えること。控えには認証情報が入るので、終わったら消す。
* **セットアップ閉鎖**: 誤ったコードで `POST /api/auth/setup` を 20 回 (待ち時間を挟みながら) → 423 と画面の `SETUP LOCKED`。右端の丸ボタンを押すと新しいコードが表示され、設定できること。
