# 要求一覧（自動生成 / 手で編集しないこと）

## ユーザーストーリー

| ID | として | したい | なぜなら | 状態 | 受入要求 |
|----|--------|--------|----------|------|----------|
| US-001 | Loupedeck Live の所有者 | PC やデスクトップソフトなしで Loupedeck Live を単独で使いたい | 常時起動の LAN 機器として設置できる | 起案中 | REQ-0001, REQ-0002, REQ-0003, REQ-0008, REQ-0021 |
| US-002 | Loupedeck Live の所有者 | キー・ノブ・ボタンの操作で HTTP / MQTT / Wake-on-LAN の動作を起こしたい | 家庭内の機器を物理操作で制御できる | 起案中 | REQ-0002, REQ-0004 |
| US-003 | Loupedeck Live の所有者 | Web UI から設定とキー表示を編集したい | ファームウェアを書き換えずに構成を変えられる | 起案中 | REQ-0005, REQ-0008, REQ-0009, REQ-0026, REQ-0028, REQ-0029 |
| US-004 | Loupedeck Live の所有者 | キーのラベル・アイコン・背景色（日本語を含む）を好みに合わせて表示したい | 各キーの役割をひと目で判別できる | 起案中 | REQ-0012, REQ-0013 |
| US-005 | 上級ユーザー | 組み込みスクリプトで操作や HTTP 結果に応じた処理とキー表示更新を書きたい | 設定だけでは表せない動作を実現できる | 起案中 | REQ-0014, REQ-0015, REQ-0030, REQ-0031 |
| US-006 | Loupedeck Live の所有者 | 誤った設定やスクリプトの暴走があっても機器が使い続けられ、設定を失いたくない | 設置後に手を触れず安定して運用できる | 起案中 | REQ-0003, REQ-0005, REQ-0006, REQ-0011, REQ-0015, REQ-0016, REQ-0017, REQ-0022, REQ-0023, REQ-0024, REQ-0025, REQ-0026, REQ-0027, REQ-0028, REQ-0029, REQ-0030 |
| US-007 | LAN 管理者 | LAN 内の他サイトの悪意あるページや過大な入力から機器を守りたい | 認証なしの LAN 機器でも意図しない操作や停止を受けない | 起案中 | REQ-0010, REQ-0011, REQ-0020 |
| US-008 | 開発者 | ビルド・ホストテストの品質基準を CI で維持したい | 実機を使わずに回帰を検出できる | 起案中 | REQ-0018, REQ-0019 |

## 要求

| ID | 種別 | 優先度 | 状態 | 要求文 | 理由 | ストーリー | 検証 |
|----|------|--------|------|--------|------|------------|------|
| REQ-0001 | functional | must | 有効 | Loupedeck Live を USB ホストポートに接続した時、システムは CDC-ACM 接続とハンドシェイクを行い、接続状態を GET /api/state で報告しなければならない | PC を介さずに Loupedeck Live を扱うことが本プロジェクトの目的のため | US-001 | manual:実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する |
| REQ-0002 | functional | must | 有効 | システムは Loupedeck の 0x82 フレームを任意のチャンク分割で再構成し、ボタン・ノブ・タッチのイベントに変換しなければならない | キー操作をアクションへ結び付ける前提として、入力イベントを正しく解釈する必要があるため | US-001, US-002 | test:components/loupedeck/test/test_proto.c::ld_rx_feed / ld_pkt_parse |
| REQ-0003 | functional | should | 有効 | USB の切断・CDC_ACM_HOST_ERROR・ack の連続失敗が起きた時、システムは接続を閉じて自動的に再接続しなければならない | 設置後に手動で再起動しなくても使い続けられるようにするため | US-001, US-006 | manual:実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する |
| REQ-0004 | functional | must | 有効 | キーのタップ・ノブの回転と押し込み・丸ボタンの押下を検出した時、システムは設定されたアクション（http / mqtt / wol / page / script）を実行しなければならない | 操作を HTTP・MQTT・WoL 等へ変換することが製品の中核機能のため | US-002 | manual:実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する |
| REQ-0005 | functional | must | 有効 | システムは config.json を保存または読込する前に、brightness 0..10・キー index 0..14（機種によらず同じ範囲で検証する。Live が使うのは 0..11、Live S は 0..14）・ボタン index 0..7・ページ数16以下・ラベル47バイト以下・重複 index なしを検証し、不正なら保存せず理由を返さなければならない | 不正な設定が実行時の誤動作や保存データの破損を起こさないようにするため | US-003, US-006 | test:components/config/test/test_config.c::config_validate |
| REQ-0006 | functional | must | 有効 | 保存された設定が不正な時、システムは旧ファイルを同じフォルダの config.json.bad に退避してから初期設定で起動し、storage.config_recovered で報告しなければならない。退避できなかった時と、読み取りエラーで中身が分からない時は、旧ファイルを config.json のまま残して初期設定を RAM 上だけで使い、storage.config_invalid_kept で報告しなければならない（Web UI からの保存時に退避を再試行し、それでも失敗したら警告のうえ上書きしてよい。前の保存が途中で切れ、完全な設定が config.json.tmp にしかない時は、上書きせず保存を断る） | バックアップなしの上書きで利用者の設定が失われた不具合を再発させないため（退避できないときの保存による上書きは、Web UI で警告したうえで認める。2026-12-22 tsk の決定） | US-006 | manual:実機で config.json を壊して起動し、.bad の退避と /api/state の storage を確認する |
| REQ-0007 | functional | must | 置換済 | LittleFS のマウントに失敗した時、システムは自動フォーマットせず1回再試行し、なお失敗なら初期設定を RAM 上だけで使って起動を続けなければならない（パーティション先頭の2消去ブロックがすべて 0xFF の初回起動だけは自動フォーマットする。LittleFS の管理情報はこの2ブロックにある） | 一時的なマウント失敗で設定・アイコン・スクリプトが全消去されることを避けるため | US-006 | manual:実機でマウント失敗を再現し、storage.degraded と非フォーマットを確認する |
| REQ-0008 | functional | must | 有効 | システムは Ethernet で DHCP により IP を取得し、mDNS ホスト名 loupedeck-standalone.local で Web UI を提供しなければならない | 利用者が LAN 上のブラウザから設定できるようにするため | US-001, US-003 | manual:実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する |
| REQ-0009 | functional | must | 有効 | システムは REST API（/api/config, /api/config/history, /api/crashes, /api/state, /api/icons, /api/fonts, /api/scripts, /api/actions/test, /api/storage/format）を提供し、設定保存後に画面を再描画しなければならない | Web UI と外部ツールが同じ手段で設定を編集できるようにするため | US-003 | manual:実機で curl により各エンドポイントの応答を確認する |
| REQ-0010 | quality | must | 有効 | POST / PUT / DELETE を受けた時、システムは X-LD-Request: 1 ヘッダが無い場合、および Origin が Host と一致しない場合（Origin: null を含む）に 403 を返さなければならない | 認証がなくても LAN 内の他サイトのページから操作されることを防ぐため | US-007 | test:components/webui/test/test_webui_util.c::test_csrf |
| REQ-0011 | quality | must | 有効 | JSON ボディの括弧ネストが16段を超えた時、システムは 400 を返さなければならない。ボディ受信が無通信10秒を3回連続、または全体30秒（フォントは120秒）を超えた時は 408 を返して接続を閉じなければならない | 過大・低速な入力で単一ワーカーの httpd が占有・スタック枯渇しないようにするため | US-007, US-006 | test:components/config/test/test_config.c::config_json_parse_limited, test:components/webui/test/test_webui_util.c::test_read |
| REQ-0012 | functional | must | 有効 | システムは背景色・アイコン・ラベルから 90x90 RGB565 のキー画像を合成して表示し、変化したキーだけを再描画しなければならない | キーの役割を表示で判別できるようにし、USB 転送量を抑えるため | US-004 | acceptance:実機で設定したラベル・アイコン・背景色のキー表示を目視する |
| REQ-0013 | functional | should | 有効 | システムは TrueType（glyf+loca）の .ttf（1KB〜3MB）だけを受け付け、構造が不正なフォントと OpenType-CFF を拒否しなければならない | 日本語ラベルを表示可能にしつつ、壊れたフォントで描画が破綻しないようにするため | US-004 | test:components/render/test/test_ttf_check.c::render_ttf_check |
| REQ-0014 | functional | should | 有効 | システムは SD カードの loupedeck/scripts/main.be を専用タスクで実行し、on_button / on_knob / on_touch / on_tick 等のハンドラと ld / net モジュールを提供しなければならない | 設定だけでは表せない動的な処理を利用者が書けるようにするため | US-005 | test:components/script/test/host_smoke.c::main, manual:実機でスクリプトを実行し ld / net の効果を確認する |
| REQ-0015 | quality | must | 有効 | スクリプトのハンドラが時間予算（既定3000ms）を超えた時、システムは timeout_error を投げ、握り潰して回り続ける場合は VM を強制停止して破棄しなければならない。VM のヒープは上限（既定2048KB）で制限しなければならない | 利用者のスクリプトの不具合でファームウェア全体が停止・メモリ枯渇することを避けるため | US-005, US-006 | test:components/script/test/host_hardening.c::main |
| REQ-0016 | functional | must | 有効 | 前回の起動が panic またはウォッチドッグでスクリプト実行中に落ちた時、システムは main.be を自動で読み込まず、Web UI を先に起動して POST /api/scripts/safe_mode/clear で解除できるようにしなければならない | スクリプト起因のクラッシュループから利用者が Web UI 経由で復旧できるようにするため | US-006 | test:components/script/test/host_hardening.c::test_safe_mode, manual:実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する, manual:実機でスクリプト実行中に panic させ、次の起動までに SD カードを抜いておき、挿し直した後の起動がセーフモードになることを確認する |
| REQ-0017 | constraint | must | 有効 | システムはスクリプトからのファイル・OS・sys・共有ライブラリ・バイトコード読み書きを無効にし、ファイルは ld.include（SD カードの loupedeck/scripts 配下）だけに限らなければならない | スクリプトが機器のファイルシステムや OS 機能を直接操作できないようにするため | US-006 | test:components/script/test/host_smoke.c::no file io / no os module |
| REQ-0018 | constraint | must | 有効 | システムは ESP-IDF v5.4.1 / esp32p4 で、自前コンポーネントを -Wall -Wextra -Werror（未使用関数・未使用変数・非推奨宣言を含む）でビルドでき、自前ソースに警告が出てはならない | 警告を放置すると不具合の兆候を見逃すため | US-008 | test:.github/workflows/build.yml::firmware |
| REQ-0019 | constraint | must | 有効 | システムは、ホストテストの合計行カバレッジが LD_COV_MIN_LINE（既定92%）未満のとき CI を失敗させなければならない | テストの網羅が下がる回帰を CI で検出するため | US-008 | test:scripts/host_coverage.sh::--fail-under-line |
| REQ-0020 | functional | should | 起案中 | システムは Web UI と REST API へのアクセスに認証を要求しなければならない | 現状は認証なしで、スクリプト内のトークンが LAN 内の誰からも読めるため | US-007 | - |
| REQ-0021 | constraint | must | 起案中 | システムは USB-A ホストポートの VBUS に 5V を供給し、Loupedeck Live を駆動できなければならない | VBUS が供給されないと Loupedeck Live が起動しないため | US-001 | - |
| REQ-0022 | functional | must | 有効 | 起動時に SD カードをマウントできない時、システムは Web UI・アクション・スクリプトを起動せず、2秒ごとにマウントを再試行し、マウントできたら自動で再起動しなければならない。カードをフォーマットしてはならない | 書き込みによる内蔵フラッシュの劣化を避けるため、設定などの保存先を SD カードだけにするため | US-006 | manual:実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する |
| REQ-0023 | functional | must | 有効 | SD カードがない時、システムは Loupedeck のキー上に「SDカードを挿してください」と表示しなければならない。カードの中身を読めて、FAT でない時（パーティション表が GPT の時を含む）は「SDカードを読めません FAT32でフォーマットしてください」と表示しなければならない。接触不良などで中身を読み取れない時は、フォーマットを勧めてはならない | 起動しない理由と直し方を、PC を使わずに本体だけで分かるようにするため | US-006 | test:components/storage/test/test_storage.c::test_sd_message, manual:実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する |
| REQ-0024 | quality | must | 有効 | 設定・アイコン・フォント・スクリプトの保存中に電源が切れた時、システムは次の起動で、保存前または保存後のどちらかの完全なファイルを使わなければならない | FAT のファイルの改名や上書きは途中で電源が切れると、ファイルが無くなったり別のファイルと中身が混ざったりするため | US-006 | test:components/storage/test/test_storage.c::test_power_cut, manual:実機で設定の保存中に電源を抜くことを10回繰り返し、毎回起動して設定が残ることを確認する |
| REQ-0025 | functional | must | 有効 | SD カードへの書き込みに失敗し、カードが応答しない時、システムは要求元にエラーを返した後に再起動し、REQ-0023 の表示を出さなければならない | このボードにはカード検出の配線がなく、書き込みエラーで判断するため | US-006 | manual:実機で動作中に SD カードを抜いて Web UI から保存し、エラーの後にキーへ挿入のお願いが出ることを確認する |
| REQ-0026 | functional | must | 有効 | SD カードをこのファームウェアで初めて使う時に config.json がなく、内蔵フラッシュに以前のファームウェアの config.json があれば、システムは設定・アイコン・フォント・スクリプトを SD カードに写してから使わなければならない。写し終えるまでは次の起動でやり直し、設定の保存を断り、main.be を自動で動かしてはならない。引き継ぎは SD カードごとに1回だけとし、内蔵フラッシュの内容は変更してはならない | 更新で利用者の設定が消えたように見えることを避けるため | US-003, US-006 | test:components/storage/test/test_storage.c::test_copy_remove, manual:以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する, manual:実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する |
| REQ-0027 | constraint | must | 有効 | システムは動作中に、スクリプトのセーフモードの印と落ちた理由の要点（どちらも NVS）以外を内蔵フラッシュに書き込んではならない | 書き込みによる内蔵フラッシュの劣化を避けるため。この2つは SD カードが不調でも残る必要があり、落ちた時と解除した時にしか書かない | US-006 | review:components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印と crashlog.c の要点だけであることをコードで確認する |
| REQ-0028 | functional | must | 有効 | 変更された設定を保存した時、システムは置き換えられる前の設定を SD カードに1世代として残し、設定の history（0〜100、既定10）を超えた古い世代を削除しなければならない。内容が変わらない保存では世代を増やしてはならない。カードの空きが足りず前の設定を残せない時は、新しい設定の保存を優先し、残せなかったことを利用者に知らせなければならない | 誤った変更をした後でも、数世代前までの設定に戻れるようにするため | US-003, US-006 | test:components/config/test/test_history.c::test_history, test:components/config/test/test_config.c::config_validate, manual:実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する |
| REQ-0029 | functional | must | 有効 | Web UI または POST /api/config/history/{番号}/restore で世代を選んだ時、システムはその設定を検証して保存し、戻す前の設定を履歴に残さなければならない。残す世代数の設定は戻す前の値を保たなければならない | 残した世代を PC で SD カードを開かずに使えるようにし、戻し間違えても元に戻せるようにするため | US-003, US-006 | manual:実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する |
| REQ-0030 | functional | must | 有効 | panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動した時、システムは次の起動で、要点を NVS に直近4件、詳細とその時のスクリプトを SD カードに直近20件残さなければならない。詳細は、例外の種類と発生アドレス、レジスタ、スタックの一部、実行中のハンドラと組み込み関数とスクリプトの行番号、ファームウェアの版と ELF の識別子、空きメモリ、直前の操作とログを含まなければならない。起動の途中で落ちた時は要点だけでよい。同じ場所で起動のたびに落ち続ける時は、記録を増やさずに回数を残さなければならない | シリアル接続のない設置先で落ちても、記録だけで後から原因を特定できるようにするため | US-005, US-006 | test:components/crashlog/test/test_crash.c::main, test:components/script/test/host_smoke.c::the script line of a native call is known, manual:実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する |
| REQ-0031 | functional | should | 有効 | スクリプトの print またはエラーが出た時、システムは2秒以内ごとにまとめて SD カードの loupedeck/log/script.log に追記し、256KB を超えたら1つ前のファイルとして残して新しいファイルに切り替えなければならない | 落ちないエラーの内容も、再起動の後に調べられるようにするため | US-005 | manual:実機でスクリプトのエラーを起こし、再起動の後も SD カードの script.log にエラーと traceback が残ることを確認する |

## 廃止・置換された要求（墓標）

| ID | 要求文 | 状態 | 廃止理由 | 置換先 |
|----|--------|------|----------|--------|
| REQ-0007 | LittleFS のマウントに失敗した時、システムは自動フォーマットせず1回再試行し、なお失敗なら初期設定を RAM 上だけで使って起動を続けなければならない（パーティション先頭の2消去ブロックがすべて 0xFF の初回起動だけは自動フォーマットする。LittleFS の管理情報はこの2ブロックにある） | 置換済 | 保存先を SD カードに変え、カードをマウントできない時は起動しないことにしたため（2026-12-22 の所有者の決定） | REQ-0022 |
