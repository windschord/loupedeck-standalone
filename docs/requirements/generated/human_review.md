# 人の判断が要る箇所（自動生成 / 手で編集しないこと）

要求の欠落と検証不能は機械で確定できないため、ここに挙げた項目を人が確認・承認する。

| 分類 | 対象 | 内容 |
|------|------|------|
| 未確認 | REQ-0001 | manual(実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する, device) 未確認 |
| 未確認 | REQ-0003 | manual(実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する, device) 未確認 |
| 未確認 | REQ-0004 | manual(実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する, device) 未確認 |
| 未確認 | REQ-0006 | manual(実機で config.json を壊して起動し、config.json.bad に写ること、config.json が変わらないことと、/api/state の storage を確認する, device) 未確認 |
| 未確認 | REQ-0008 | manual(実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する, device) 未確認 |
| 未確認 | REQ-0009 | manual(実機で curl により各エンドポイントの応答を確認する, device) 未確認 |
| 未確認 | REQ-0012 | acceptance(実機で設定したラベル・アイコン・背景色のキー表示を目視する, device) 未確認 |
| 未確認 | REQ-0014 | manual(実機でスクリプトを実行し ld / net の効果を確認する, device) 未確認 |
| 未確認 | REQ-0016 | manual(実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する, device) 未確認 |
| 未確認 | REQ-0016 | manual(実機でスクリプト実行中に panic させ、次の起動までに SD カードを抜いておき、挿し直した後の起動がセーフモードになることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0020 | review(scripts/check_auth_guards.sh が、公開する3つ以外の全ての Web ハンドラに認証の検査があることを CI で確認し、検査の区分が docs/AUTH.md の表と合うことをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0020 | manual(実機で、ログアウトしたブラウザで / を開くとログイン画面だけが出ることと、認証なしの curl で GET /api/config、GET /api/state、POST /api/press が 401 になることを確認する, device) 未確認 |
| 未確認 | REQ-0021 | manual(実機で給電ハブなどを挟まず本体の USB-A ポートに Loupedeck Live を直結し、起動してキー表示と操作が動くことを確認する, device) 未確認 |
| 未確認 | REQ-0022 | manual(実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する, device) 未確認 |
| 未確認 | REQ-0023 | manual(実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する, device) 未確認 |
| 未確認 | REQ-0024 | manual(実機で設定の保存中に電源を抜くことを10回繰り返し、毎回起動して設定が残ることを確認する, device) 未確認 |
| 未確認 | REQ-0025 | manual(実機で動作中に SD カードを抜いて Web UI から保存し、エラーの後にキーへ挿入のお願いが出ることを確認する, device) 未確認 |
| 未確認 | REQ-0026 | manual(以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する, device) 未確認 |
| 未確認 | REQ-0026 | manual(実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0027 | review(components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印、crashlog.c の要点、パスワードと API トークンの記録、Spotify の連携情報、認証をオフにする設定、以前の PC 連携を解除済みにした印だけであることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0028 | manual(実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する, device) 未確認 |
| 未確認 | REQ-0029 | manual(実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する, device) 未確認 |
| 未確認 | REQ-0030 | manual(実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0031 | review(components/script で、スクリプトのログを SD カードに書く処理がないことを確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0032 | manual(実機で押すたびに数を増やして ld.save するスクリプトを動かし、3秒待って電源を入れ直しても続きの数から始まることを確認する, device) 未確認 |
| 未確認 | REQ-0033 | manual(実機で設定を変えて保存し、保存ボタンの隣の日時が変わること、画面を開き直しても電源を入れ直しても同じ日時が出ること、history を 0 にしても出ること、何も変えずに保存すると「変更がないので、書き込みませんでした」と出て日時が変わらないこと、設定を変えてから、時刻を送らずに保存する（X-LD-Time のない PUT）と「記録なし」になることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0034 | review(scripts/check_auth_guards.sh が、認証をオフにできるハンドラを h_state と h_press だけに限ることを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0034 | manual(実機で、アカウントタブの設定をオフにすると認証なしの curl で GET /api/state と、X-LD-Request を付けた POST /api/press が通り、GET /api/config と POST /api/actions/test は 401 のままであることを確認する。認証なしの GET /api/state の応答に serial と note がなく、curl で Host ヘッダを evil.example に変えると 401 になることを確認する。電源を入れ直してもオフのままで、オンに戻すとすぐに 401 になり、パスワードを初期化して設定し直した後はオンであることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0035 | review(components/webui/webui.c の h_press が番号だけを受け取り、丸ボタンのイベントに remote を付け、main/main.c が remote のイベントを auth_service_button に渡さないことをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0035 | manual(実機で、POST /api/press の key と button で、割り当てたアクションの実行とページの切り替えが起きることを確認する。起動から60秒以内に button 7 を送り続けても、パスワードの初期化が始まらないことを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0037 | review(scripts/check_flash_layout.py が、保存領域の位置が変わらないことと、通常の書き込みが保存領域に触れないことを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0037 | manual(実機で、設定・アイコン・フォント・スクリプト・ld.save の値・パスワード・API トークン・連携を用意し、ファームウェアを idf.py flash で書き込み直して、すべてがそのまま使えることを確認する。保存の形式を変えるファームウェアを作った時は、前の形式のデータを入れた実機に書き込み、そのまま使えることと、元のデータが残ることを確認する, device) 未確認 |
| 未確認 | REQ-0038 | manual(実機で、番号のない config.json のカードを挿して起動し、設定がそのまま使え、何か1つ変えて保存すると format が書かれることを確認する。形式の番号を上げたファームウェアを作った時は、前の形式のカードで起動し、設定が使えることと、config.json.format-<番号> に元のファイルがあることを確認する, device) 未確認 |
| 未確認 | REQ-0039 | manual(実機で、PC で config.json の format を 99 に書き換えて起動し、初期設定の表示と Web UI の案内が出ること、config.json が変わらないこと、番号を戻すと元の設定で動くことを確認する, device) 未確認 |
| 未確認 | REQ-0040 | acceptance(実機で、Web UI の一覧から内蔵アイコンを選んで色を付け、キーとダイヤル横の画面を見る, device) 未確認 |
| 未確認 | REQ-0041 | acceptance(実機で Spotify を再生し、音量のダイヤルを回す。次に、スマホなど別の機器で音量を変える, device) 未確認 |
| 未確認 | REQ-0042 | acceptance(実機で、Spotify の再生のキーをオン・オフを切り替えるキーに設定し、再生、一時停止、Spotify との連携の解除を順に行う, device) 未確認 |
| 未確認 | REQ-0043 | acceptance(設定ファイルのない SD カードを挿して、実機を起動する。次に、自分の設定が入ったカードで起動する, device) 未確認 |
| 検証手段の確認 | REQ-0044 | review(components/spotify の redirect URI が 127.0.0.1 のままで、許可コードを受け取る入口が POST /api/services/<id>/auth/finish だけであることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 要求の確定待ち | REQ-0045 | draft のまま。active にするか判断が必要 |
| 未確認 | REQ-0046 | acceptance(実機で Spotify を再生しながら、プレイリストのノブを回して5秒待つ。次に、もう一度回して押す, device) 未確認 |
| 要求の確定待ち | REQ-0047 | draft のまま。active にするか判断が必要 |
| 要求の確定待ち | REQ-0048 | draft のまま。active にするか判断が必要 |
| 未確認 | REQ-0049 | acceptance(実機で、音量の役割だけのノブに、再生と一時停止を切り替えるアクションを押し込みとして設定し、再生中に2回押す, device) 未確認 |
