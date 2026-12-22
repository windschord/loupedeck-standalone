# トレーサビリティマトリクス（自動生成 / 手で編集しないこと）

ユーザーストーリー → 要求 → 検証手段。テストの合格条件はこの表がすべて埋まっていること。
取下げ（dropped）のストーリーは達成対象外のため掲載しない。

| ストーリー | 要求 | 要求文 | 検証手段 |
|------------|------|--------|----------|
| US-001 | REQ-0001 | Loupedeck Live を USB ホストポートに接続した時、システムは CDC-ACM 接続とハンドシェイクを行い、接続状態を GET /api/state で報告しなければならない | manual:実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する |
| US-001 | REQ-0002 | システムは Loupedeck の 0x82 フレームを任意のチャンク分割で再構成し、ボタン・ノブ・タッチのイベントに変換しなければならない | test:components/loupedeck/test/test_proto.c::ld_rx_feed / ld_pkt_parse |
| US-001 | REQ-0003 | USB の切断・CDC_ACM_HOST_ERROR・ack の連続失敗が起きた時、システムは接続を閉じて自動的に再接続しなければならない | manual:実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する |
| US-001 | REQ-0008 | システムは Ethernet で DHCP により IP を取得し、mDNS ホスト名 loupedeck-standalone.local で Web UI を提供しなければならない | manual:実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する |
| US-001 | REQ-0021 | システムは USB-A ホストポートの VBUS に 5V を供給し、Loupedeck Live を駆動できなければならない | manual:実機で給電ハブなどを挟まず本体の USB-A ポートに Loupedeck Live を直結し、起動してキー表示と操作が動くことを確認する |
| US-002 | REQ-0002 | システムは Loupedeck の 0x82 フレームを任意のチャンク分割で再構成し、ボタン・ノブ・タッチのイベントに変換しなければならない | test:components/loupedeck/test/test_proto.c::ld_rx_feed / ld_pkt_parse |
| US-002 | REQ-0004 | キーのタップ・ノブの回転と押し込み・丸ボタンの押下を検出した時、システムは設定されたアクション（http / mqtt / wol / page / script）を実行しなければならない | manual:実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する |
| US-003 | REQ-0005 | システムは config.json を保存または読込する前に、brightness 0..10・キー index 0..14（機種によらず同じ範囲で検証する。Live が使うのは 0..11、Live S は 0..14）・ボタン index 0..7・ページ数16以下・ラベル47バイト以下・重複 index なしを検証し、不正なら保存せず理由を返さなければならない | test:components/config/test/test_config.c::config_validate |
| US-003 | REQ-0008 | システムは Ethernet で DHCP により IP を取得し、mDNS ホスト名 loupedeck-standalone.local で Web UI を提供しなければならない | manual:実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する |
| US-003 | REQ-0009 | システムは REST API（/api/config, /api/config/history, /api/crashes, /api/state, /api/icons, /api/fonts, /api/scripts, /api/actions/test, /api/storage/format）を提供し、設定保存後に画面を再描画しなければならない | manual:実機で curl により各エンドポイントの応答を確認する |
| US-003 | REQ-0026 | SD カードをこのファームウェアで初めて使う時に config.json がなく、内蔵フラッシュに以前のファームウェアの config.json があれば、システムは設定・アイコン・フォント・スクリプトを SD カードに写してから使わなければならない。写し終えるまでは次の起動でやり直し、設定の保存を断り、main.be を自動で動かしてはならない。引き継ぎは SD カードごとに1回だけとし、内蔵フラッシュの内容は変更してはならない | test:components/storage/test/test_storage.c::test_copy_remove, manual:以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する, manual:実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する |
| US-003 | REQ-0028 | 変更された設定を保存した時、システムは置き換えられる前の設定を SD カードに1世代として残し、設定の history（0〜100、既定10）を超えた古い世代を削除しなければならない。内容が変わらない保存では世代を増やしてはならない。カードの空きが足りず前の設定を残せない時は、新しい設定の保存を優先し、残せなかったことを利用者に知らせなければならない | test:components/config/test/test_history.c::test_history, test:components/config/test/test_config.c::config_validate, manual:実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する |
| US-003 | REQ-0029 | Web UI または POST /api/config/history/{番号}/restore で世代を選んだ時、システムはその設定を検証して保存し、戻す前の設定を履歴に残さなければならない。残す世代数の設定は戻す前の値を保たなければならない | manual:実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する |
| US-003 | REQ-0033 | Web UI は、今の設定を保存した日時を保存ボタンの隣に表示しなければならない。システムは日時を、保存する時にブラウザから受け取り、設定と同じ書き込みで SD カードに残さなければならない。日時のためだけに書き込んではならない。内容が変わらない保存では書き込まず、日時を変えずに、変更がなかったことを利用者に知らせなければならない。日時が分からない時は、日時の代わりに記録がないことを表示しなければならない | test:components/config/test/test_config.c::test_saved_at, manual:実機で設定を変えて保存し、保存ボタンの隣の日時が変わること、画面を開き直しても電源を入れ直しても同じ日時が出ること、history を 0 にしても出ること、何も変えずに保存すると「変更がないので、書き込みませんでした」と出て日時が変わらないこと、時刻を送らずに保存する（X-LD-Time のない PUT）と「記録なし」になることを確認する |
| US-004 | REQ-0012 | システムは背景色・アイコン・ラベルから 90x90 RGB565 のキー画像を合成して表示し、変化したキーだけを再描画しなければならない | acceptance:実機で設定したラベル・アイコン・背景色のキー表示を目視する |
| US-004 | REQ-0013 | システムは TrueType（glyf+loca）の .ttf（1KB〜3MB）だけを受け付け、構造が不正なフォントと OpenType-CFF を拒否しなければならない | test:components/render/test/test_ttf_check.c::render_ttf_check |
| US-005 | REQ-0014 | システムは SD カードの loupedeck/scripts/main.be を専用タスクで実行し、on_button / on_knob / on_touch / on_tick 等のハンドラと ld / net モジュールを提供しなければならない | test:components/script/test/host_smoke.c::main, manual:実機でスクリプトを実行し ld / net の効果を確認する |
| US-005 | REQ-0015 | スクリプトのハンドラが時間予算（既定3000ms）を超えた時、システムは timeout_error を投げ、握り潰して回り続ける場合は VM を強制停止して破棄しなければならない。VM のヒープは上限（既定2048KB）で制限しなければならない | test:components/script/test/host_hardening.c::main |
| US-005 | REQ-0030 | panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動した時、システムは次の起動で、要点を NVS に直近4件、詳細とその時のスクリプトを SD カードに直近20件残さなければならない。詳細は、例外の種類と発生アドレス、レジスタ、スタックの一部、実行中のハンドラと組み込み関数とスクリプトの行番号、ファームウェアの版と ELF の識別子、空きメモリ、直前の操作とログを含まなければならない。起動の途中で落ちた時は要点だけでよい。同じ場所で起動のたびに落ち続ける時は、記録を増やさずに回数を残さなければならない | test:components/crashlog/test/test_crash.c::main, test:components/script/test/host_smoke.c::the script line of a native call is known, manual:実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する |
| US-005 | REQ-0031 | システムはスクリプトの print とエラーを RAM にだけ持ち、落ちた時の記録に含める直前の行を除いて、SD カードに書き込んではならない | review:components/script で、スクリプトのログを SD カードに書く処理がないことを確認する |
| US-006 | REQ-0003 | USB の切断・CDC_ACM_HOST_ERROR・ack の連続失敗が起きた時、システムは接続を閉じて自動的に再接続しなければならない | manual:実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する |
| US-006 | REQ-0005 | システムは config.json を保存または読込する前に、brightness 0..10・キー index 0..14（機種によらず同じ範囲で検証する。Live が使うのは 0..11、Live S は 0..14）・ボタン index 0..7・ページ数16以下・ラベル47バイト以下・重複 index なしを検証し、不正なら保存せず理由を返さなければならない | test:components/config/test/test_config.c::config_validate |
| US-006 | REQ-0006 | 保存された設定が不正な時、システムは旧ファイルを同じフォルダの config.json.bad に退避してから初期設定で起動し、storage.config_recovered で報告しなければならない。退避できなかった時と、読み取りエラーで中身が分からない時は、旧ファイルを config.json のまま残して初期設定を RAM 上だけで使い、storage.config_invalid_kept で報告しなければならない（Web UI からの保存時に退避を再試行し、それでも失敗したら警告のうえ上書きしてよい。前の保存が途中で切れ、完全な設定が config.json.tmp にしかない時は、上書きせず保存を断る） | manual:実機で config.json を壊して起動し、.bad の退避と /api/state の storage を確認する |
| US-006 | REQ-0011 | JSON ボディの括弧ネストが16段を超えた時、システムは 400 を返さなければならない。ボディ受信が無通信10秒を3回連続、または全体30秒（フォントは120秒）を超えた時は 408 を返して接続を閉じなければならない | test:components/config/test/test_config.c::config_json_parse_limited, test:components/webui/test/test_webui_util.c::test_read |
| US-006 | REQ-0015 | スクリプトのハンドラが時間予算（既定3000ms）を超えた時、システムは timeout_error を投げ、握り潰して回り続ける場合は VM を強制停止して破棄しなければならない。VM のヒープは上限（既定2048KB）で制限しなければならない | test:components/script/test/host_hardening.c::main |
| US-006 | REQ-0016 | 前回の起動が panic またはウォッチドッグでスクリプト実行中に落ちた時、システムは main.be を自動で読み込まず、Web UI を先に起動して POST /api/scripts/safe_mode/clear で解除できるようにしなければならない | test:components/script/test/host_hardening.c::test_safe_mode, manual:実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する, manual:実機でスクリプト実行中に panic させ、次の起動までに SD カードを抜いておき、挿し直した後の起動がセーフモードになることを確認する |
| US-006 | REQ-0017 | システムはスクリプトからのファイル・OS・sys・共有ライブラリ・バイトコード読み書きを無効にし、ファイルは ld.include（SD カードの loupedeck/scripts 配下）だけに限らなければならない | test:components/script/test/host_smoke.c::no file io / no os module |
| US-006 | REQ-0022 | 起動時に SD カードをマウントできない時、システムは Web UI・アクション・スクリプトを起動せず、2秒ごとにマウントを再試行し、マウントできたら自動で再起動しなければならない。カードをフォーマットしてはならない | manual:実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する |
| US-006 | REQ-0023 | SD カードがない時、システムは Loupedeck のキー上に「SDカードを挿してください」と表示しなければならない。カードの中身を読めて、FAT でない時（パーティション表が GPT の時を含む）は「SDカードを読めません FAT32でフォーマットしてください」と表示しなければならない。接触不良などで中身を読み取れない時は、フォーマットを勧めてはならない | test:components/storage/test/test_storage.c::test_sd_message, manual:実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する |
| US-006 | REQ-0024 | 設定・アイコン・フォント・スクリプトの保存中に電源が切れた時、システムは次の起動で、保存前または保存後のどちらかの完全なファイルを使わなければならない | test:components/storage/test/test_storage.c::test_power_cut, manual:実機で設定の保存中に電源を抜くことを10回繰り返し、毎回起動して設定が残ることを確認する |
| US-006 | REQ-0025 | SD カードへの書き込みに失敗し、カードが応答しない時、システムは要求元にエラーを返した後に再起動し、REQ-0023 の表示を出さなければならない | manual:実機で動作中に SD カードを抜いて Web UI から保存し、エラーの後にキーへ挿入のお願いが出ることを確認する |
| US-006 | REQ-0026 | SD カードをこのファームウェアで初めて使う時に config.json がなく、内蔵フラッシュに以前のファームウェアの config.json があれば、システムは設定・アイコン・フォント・スクリプトを SD カードに写してから使わなければならない。写し終えるまでは次の起動でやり直し、設定の保存を断り、main.be を自動で動かしてはならない。引き継ぎは SD カードごとに1回だけとし、内蔵フラッシュの内容は変更してはならない | test:components/storage/test/test_storage.c::test_copy_remove, manual:以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する, manual:実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する |
| US-006 | REQ-0027 | システムは動作中に、スクリプトのセーフモードの印、落ちた理由の要点、パスワードと API トークンの記録、Spotify の連携情報（Client ID と refresh token）、以前の PC 連携を解除済みにした印（いずれも NVS）以外を内蔵フラッシュに書き込んではならない | review:components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印、crashlog.c の要点、パスワードと API トークンの記録、Spotify の連携情報、以前の PC 連携を解除済みにした印だけであることをコードで確認する |
| US-006 | REQ-0028 | 変更された設定を保存した時、システムは置き換えられる前の設定を SD カードに1世代として残し、設定の history（0〜100、既定10）を超えた古い世代を削除しなければならない。内容が変わらない保存では世代を増やしてはならない。カードの空きが足りず前の設定を残せない時は、新しい設定の保存を優先し、残せなかったことを利用者に知らせなければならない | test:components/config/test/test_history.c::test_history, test:components/config/test/test_config.c::config_validate, manual:実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する |
| US-006 | REQ-0029 | Web UI または POST /api/config/history/{番号}/restore で世代を選んだ時、システムはその設定を検証して保存し、戻す前の設定を履歴に残さなければならない。残す世代数の設定は戻す前の値を保たなければならない | manual:実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する |
| US-006 | REQ-0030 | panic・ウォッチドッグ・スクリプトの停止不能・電圧低下で再起動した時、システムは次の起動で、要点を NVS に直近4件、詳細とその時のスクリプトを SD カードに直近20件残さなければならない。詳細は、例外の種類と発生アドレス、レジスタ、スタックの一部、実行中のハンドラと組み込み関数とスクリプトの行番号、ファームウェアの版と ELF の識別子、空きメモリ、直前の操作とログを含まなければならない。起動の途中で落ちた時は要点だけでよい。同じ場所で起動のたびに落ち続ける時は、記録を増やさずに回数を残さなければならない | test:components/crashlog/test/test_crash.c::main, test:components/script/test/host_smoke.c::the script line of a native call is known, manual:実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する |
| US-006 | REQ-0031 | システムはスクリプトの print とエラーを RAM にだけ持ち、落ちた時の記録に含める直前の行を除いて、SD カードに書き込んではならない | review:components/script で、スクリプトのログを SD カードに書く処理がないことを確認する |
| US-006 | REQ-0032 | スクリプトが ld.save(名前, 値) を呼んで値が変わった時、システムは2秒以内ごとにまとめて SD カードの loupedeck/script-data.json に保存し、再起動とスクリプトの再読込の後も ld.load(名前) で返さなければならない。値が変わらない時は書き込んではならない。小数は有効6桁に丸めてよい。全ての名前と値の合計が 32KB を超える保存は、例外で断らなければならない。起動時にファイルを読み取れなかった時は、元のファイルを上書きしないように保存を例外で断らなければならない。全消去の後は、動いていたスクリプトが古い値を書き戻せないように、スクリプトを読み込み直すまで保存を例外で断らなければならない | test:components/script/test/host_smoke.c::test_saved_data, test:components/config/test/test_script_data.c::main, manual:実機で押すたびに数を増やして ld.save するスクリプトを動かし、3秒待って電源を入れ直しても続きの数から始まることを確認する |
| US-007 | REQ-0010 | POST / PUT / DELETE を受けた時、システムは X-LD-Request: 1 ヘッダが無い場合、および Origin が Host と一致しない場合（Origin: null を含む）に 403 を返さなければならない | test:components/webui/test/test_webui_util.c::test_csrf |
| US-007 | REQ-0011 | JSON ボディの括弧ネストが16段を超えた時、システムは 400 を返さなければならない。ボディ受信が無通信10秒を3回連続、または全体30秒（フォントは120秒）を超えた時は 408 を返して接続を閉じなければならない | test:components/config/test/test_config.c::config_json_parse_limited, test:components/webui/test/test_webui_util.c::test_read |
| US-007 | REQ-0020 | システムは Web UI と REST API へのアクセスに認証を要求しなければならない | **未定義** |
| US-008 | REQ-0018 | システムは ESP-IDF v6.0.1 / esp32p4 で、自前コンポーネントを -Wall -Wextra -Werror（未使用関数・未使用変数・非推奨宣言を含む）でビルドでき、自前ソースに警告が出てはならない | test:.github/workflows/build.yml::firmware |
| US-008 | REQ-0019 | システムは、ホストテストの合計行カバレッジが LD_COV_MIN_LINE（既定92%）未満のとき CI を失敗させなければならない | test:scripts/host_coverage.sh::--fail-under-line |

## ストーリー未紐付けの有効要求

- なし

## カバレッジ

- 検証手段が定義された有効要求: 31/31（100%）
