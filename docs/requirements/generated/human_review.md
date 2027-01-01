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
| 検証手段の確認 | REQ-0027 | review(components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印、crashlog.c の要点、パスワードと API トークンの記録、Spotify の連携情報、認証をオフにする設定、以前の PC 連携を解除済みにした印、最も新しいリリースの番号（upgrade.c）だけであることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0028 | manual(実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する, device) 未確認 |
| 未確認 | REQ-0029 | manual(実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する, device) 未確認 |
| 未確認 | REQ-0030 | manual(実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0031 | review(components/script で、スクリプトのログを SD カードに書く処理がないことを確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0032 | manual(実機で押すたびに数を増やして ld.save するスクリプトを動かし、3秒待って電源を入れ直しても続きの数から始まることを確認する, device) 未確認 |
| 未確認 | REQ-0033 | manual(実機で設定を変えて保存し、保存ボタンの隣の日時が変わること、画面を開き直しても電源を入れ直しても同じ日時が出ること、history を 0 にしても出ること、何も変えずに保存すると「変更がないので、書き込みませんでした」と出て日時が変わらないこと、設定を変えてから、時刻を送らずに保存する（X-LD-Time のない PUT）と「記録なし」になることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0034 | review(scripts/check_auth_guards.sh が、認証をオフにできるハンドラを h_state と h_press だけに限ることを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0034 | manual(実機で、Web UI の「連携」の「ほかのアプリからの操作」で設定をオフにすると認証なしの curl で GET /api/state と、X-LD-Request を付けた POST /api/press が通り、GET /api/config と POST /api/actions/test は 401 のままであることを確認する。認証なしの GET /api/state の応答に serial と note がなく、curl で Host ヘッダを evil.example に変えると 401 になることを確認する。電源を入れ直してもオフのままで、オンに戻すとすぐに 401 になり、パスワードを初期化して設定し直した後はオンであることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0035 | review(components/webui/webui.c の h_press が番号だけを受け取り、丸ボタンのイベントに remote を付け、main/main.c が remote のイベントを auth_service_button に渡さないことをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0035 | manual(実機で、POST /api/press の key と button で、割り当てたアクションの実行とページの切り替えが起きることを確認する。起動から60秒以内に button 7 を送り続けても、パスワードの初期化が始まらないことを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0036 | review(main/main.c が、remote の押下（POST /api/press）を ip_screen_ui_button と ip_screen_ui_touch に渡さないことをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0036 | manual(実機で左端の丸ボタンを押し続け、押した時に1ページ目へ切り替わり、10秒で離す前に IP アドレスとホスト名が出ること、そのアドレスで Web UI を開けること、キー・丸ボタン・ダイヤルのどれを押しても割り当てが動かずに戻ること、30秒で戻ることを確認する。10秒より前に離すと IP アドレスが出ないことと、右端の丸ボタンの長押しでパスワードを初期化できることも確認する。LAN ケーブルを抜くと案内に変わり、挿し直すと取得中を経て IP アドレスが出ることを確認する, device) 未確認 |
| 未確認 | REQ-0036 | manual(実機でパスワードを初期化し、セットアップコードの上下に IP アドレスとホスト名が出ることと、パスワードを設定すると元のキー表示に戻ることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0037 | review(scripts/check_flash_layout.py が、保存領域の位置が変わらないことと、通常の書き込みが保存領域に触れないことを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0037 | manual(実機で、設定・アイコン・フォント・スクリプト・ld.save の値・パスワード・API トークン・連携を用意し、ファームウェアを idf.py flash で書き込み直して、すべてがそのまま使えることを確認する。保存の形式を変えるファームウェアを作った時は、前の形式のデータを入れた実機に書き込み、そのまま使えることと、元のデータが残ることを確認する, device) 未確認 |
| 未確認 | REQ-0038 | manual(実機で、番号のない config.json のカードを挿して起動し、設定がそのまま使え、何か1つ変えて保存すると format が書かれることを確認する。形式の番号を上げたファームウェアを作った時は、前の形式のカードで起動し、設定が使えることと、config.json.format-<番号> に元のファイルがあることを確認する, device) 未確認 |
| 未確認 | REQ-0040 | acceptance(実機で、Web UI の一覧から内蔵アイコンを選んで色を付け、キーとダイヤル横の画面を見る, device) 未確認 |
| 未確認 | REQ-0041 | acceptance(実機で Spotify を再生し、音量のダイヤルを回す。次に、スマホなど別の機器で音量を変える, device) 未確認 |
| 未確認 | REQ-0042 | acceptance(実機で、Spotify の再生のキーをオン・オフを切り替えるキーに設定し、再生、一時停止、Spotify との連携の解除を順に行う, device) 未確認 |
| 未確認 | REQ-0043 | acceptance(設定ファイルのない SD カードを挿して、実機を起動する。次に、自分の設定が入ったカードで起動する, device) 未確認 |
| 検証手段の確認 | REQ-0044 | review(components/spotify の redirect URI が 127.0.0.1 のままで、許可コードを受け取る入口が POST /api/services/<id>/auth/finish だけであることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 要求の確定待ち | REQ-0045 | draft のまま。active にするか判断が必要 |
| 未確認 | REQ-0046 | acceptance(実機で Spotify を再生しながら、プレイリストのノブを回して5秒待つ。次に、もう一度回して押す, device) 未確認 |
| 未確認 | REQ-0047 | acceptance(実機で、プレイリストのノブと曲のノブを同じページの別々の位置に置く。プレイリストのノブを回し、押さずに曲のノブを回して、押す。次に、Spotify が作ったプレイリストを候補にして同じ操作をする, device) 未確認 |
| 検証手段の確認 | REQ-0048 | review(main/main.c の redraw_all と on_ld_event が、選んでいる候補を参照しないことをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0048 | acceptance(実機で、再生のキーとプレイリストのノブを同じページに置き、ノブを回して候補を出したまま、再生のキーを押す, device) 未確認 |
| 未確認 | REQ-0049 | acceptance(実機で、音量の役割だけのノブに、再生と一時停止を切り替えるアクションを押し込みとして設定し、再生中に2回押す, device) 未確認 |
| 未確認 | REQ-0050 | acceptance(実機を再起動し、プレイリストのノブと曲のノブを、どちらも回さずに見る。次に、それぞれを回して、少し待ち、候補を押して決める。最後に、役割を2つ割り当てたノブを、回さずに押して切り替える, device) 未確認 |
| 検証手段の確認 | REQ-0051 | review(main/main.c の app_main が、nvs_keep_init と storage_mount の後、保存したデータを使うものを起動する前に、古いファームウェアかどうかを確かめて止めることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0051 | manual(docs/TESTING.md 7章の「古いファームウェアを止める」と「NVS の形式が新しすぎる時」の手順で、キーに案内が出て Web UI につながらないこと、新しいほうを書き込み直すと設定・パスワード・連携がそのまま使えること、開発中のビルドは止まらないことを確認する, device) 未確認 |
| 未確認 | REQ-0052 | manual(実機で、バックアップファイルの config の format を 99 に書き換えて読み込み、ファームウェアを新しくしてから読み込み直す案内が出て、今の設定が変わらないことを確認する, device) 未確認 |
| 未確認 | REQ-0053 | acceptance(実機で、四辺に模様か文字のあるジャケットのプレイリストを、ラベルのあるキーと、上・中・下のノブに割り当てる。正面と、普段座る位置から見る, device) 未確認 |
| 未確認 | REQ-0054 | acceptance(Web UI で、機能の一覧から「再生中の曲のジャケット」をキーへ、「プレイリストを選ぶ」をノブへ引いて置く, manual) 未確認 |
| 未確認 | REQ-0055 | manual(docs/TESTING.md 7章の「NVS に保存できない時の表示」の手順で、Web UI の上と本体のキーに、保存できないことと次にすることが読める形で出ることを確認する, device) 未確認 |
| 未確認 | REQ-0056 | acceptance(実機で、キーに大きさ「小」で「Meeting」「Speaker」、大きさ「中」で「Smart Home」「SmartHome」と設定し、ノブに大きさ「小」で「Volume」を、文字だけ、内蔵アイコン付き、値のバー付きで設定して、普段座る位置から見る。日本語のフォントを入れて、もう一度見る, device) 未確認 |
| 検証手段の確認 | REQ-0057 | review(ファームウェアのビルドの CI（build.yml）で、scripts/check_label_font.py が、Web 画面の文字の幅と行の高さを、ファームウェアに入るフォントと比べる) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0057 | acceptance(ブラウザで Web 画面を開き、キーのラベルを「SmartHome」「Living Room Light」、ノブのラベルを「Dimmer」にして保存し、本体と見比べる, device) 未確認 |
| 検証手段の確認 | REQ-0058 | review(main/main.c の in_use と components/render/render.c の put_run が、流す名前を、今の曲、選んでいる候補、操作しているキーとノブの名前だけに絞ることを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0058 | acceptance(実機で、収まらない長さの日本語と英語の曲を再生し、ノブの横と、再生中の曲のキーを見る。次に、プレイリストのノブを回して長い名前の候補で止める。最後に、大きさ「中」で「Living Room Ceiling Light Switch」と付けたキーに触れて、すぐ離す。流れている間に、音量のノブを回し、別のキーを押す, device) 未確認 |
| 検証手段の確認 | REQ-0059 | review(components/services/svc_img.c の card_worker と net_worker が、カードにある画像を取得の終わりを待たずに読み、カードへの書き込みを取得した時だけ行い、失敗しても設定の保存に関わる処理を呼ばないことを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0059 | acceptance(実機で、プレイリストのノブを端まで回して、初めてのジャケットが出るまでを見る。次に、逆に回して戻る。1 分待って電源を入れ直し、時計が合ってから同じように回す。最後に連携を解除し、SD カードの loupedeck/cache を見る, device) 未確認 |
| 検証手段の確認 | REQ-0060 | review(components/actions/actions.c が、キューに入れる前に queued(on) を、実行し終わった時と入れられなかった時に queued(off) を呼び、components/spotify/spotify.c の sp_queued と optimistic が、失敗した時に元の状態へ戻すことを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0060 | acceptance(実機で、オン・オフを切り替えるキーにしたシャッフルと再生を押す。次に、ルーターの電源を抜いて、30 秒以内にもう一度押す, device) 未確認 |
| 検証手段の確認 | REQ-0061 | review(components/spotify/spotify.c で、Spotify への要求がどれも api か fetch_cover を通り、トークンの更新と oEmbed を含む 429 の答えのたびに back_off を呼び、poll_once、lists_work、songs_work、covers_work が、その時刻まで要求を送らないことを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 検証手段の確認 | REQ-0062 | review(components/spotify/spotify.c の no_device が、状態を読めていない時と古い時に偽になることを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0062 | acceptance(実機で、Spotify をどの機器でも開いていない状態にして、Music のページを見る。音量のノブを回し、シャッフルのキーを押す。次に、スマホで Spotify を開いて、Player のノブで選ぶ, device) 未確認 |
| 検証手段の確認 | REQ-0063 | review(components/render/render.c の render_key_face が、サービスのアイコンを、設定した内蔵アイコンと同じ draw_icon_key で描くことを、コードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0063 | acceptance(実機で、ラベルもアイコンもない Spotify のキー（再生、シャッフル、曲の一覧）と、アイコンのない音量のノブを設定し、最初から入っている設定のページと見比べる。シャッフルを切り替え、曲の一覧を開く, device) 未確認 |
| 検証手段の確認 | REQ-0070 | review(.github/workflows/webui-browser.yml が、本物の Chrome と Safari で components/webui/test/browser/test_place_ui.js を動かし、一覧からキーとノブへマウスで引いて置けること、置けない所で何も変わらないこと、押すだけでも置けることを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0070 | acceptance(実機の Web UI を Mac の Safari と Chrome で開き、「次の曲」を空のキーへ、「音量」をノブへ引いて離し、「本体に保存」を押す。スマートフォンで、空のキーの「＋」を押して機能を選ぶ, device) 未確認 |
| 検証手段の確認 | REQ-0071 | review(.github/workflows/webui-browser.yml が、本物の Chrome と Safari で、置いても本体への書き込みが起きないこと、元に戻せること、足りない項目がある時に保存せずその場所を開くこと、直すと保存できることを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
| 検証手段の確認 | REQ-0072 | review(.github/workflows/webui-browser.yml が、本物の Chrome と Safari で components/webui/test/browser/test_playlists.js を動かし、リンクを貼って足す、並べ替える、外す、保存することを CI で確認する) 形だけでなく、要求を確かめる手段になっているか |
