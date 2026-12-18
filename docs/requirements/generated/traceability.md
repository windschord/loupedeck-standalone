# トレーサビリティマトリクス（自動生成 / 手で編集しないこと）

ユーザーストーリー → 要求 → 検証手段。テストの合格条件はこの表がすべて埋まっていること。
取下げ（dropped）のストーリーは達成対象外のため掲載しない。

| ストーリー | 要求 | 要求文 | 検証手段 |
|------------|------|--------|----------|
| US-001 | REQ-0001 | Loupedeck Live が USB-A ホストポートに接続された時、システムは USB CDC-ACM（ボーレート 256000）のホストとして接続し、切断後も自動で再接続しなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（実機での CDC-ACM 接続確認。インターフェース番号は Issue #1、line coding は Issue #2、DTR/RTS は Issue #3） |
| US-001 | REQ-0003 | USB 接続の確立後、システムは疑似 WebSocket Upgrade を送信し、最初の受信チャンクが HTTP/1.1 で始まる場合にのみ接続成功としなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（応答が複数 USB パケットに分割される場合は Issue #4） |
| US-001 | REQ-0004 | ペイロード長が 125 バイトを超える送信の時、システムは 14 バイトの長形式 WebSocket 風プレフィックスを付与しなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（デバイスが 126 から 255 バイトの長形式を受け付けるか。Issue #5） |
| US-001 | REQ-0006 | キー画像を描画する時、システムは RGB565 リトルエンディアンの 90x90 バッファを 1 回の FRAMEBUFF あたり 16200 バイト以下に分割して送り、最後に DRAW を 1 回だけ送らなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（複数 FRAMEBUFF 後の単一 DRAW で全て反映されるか。Issue #6） |
| US-001 | REQ-0007 | Loupedeck Live でキーのタッチ、ノブの回転と押し込み、ボタンの押下が起きた時、システムはそれぞれをイベントとしてデコードしなければならない | test:components/loupedeck/test/test_proto.c |
| US-001 | REQ-0011 | システムは、USB-A ホストポートの VBUS に 5V が供給され、Loupedeck と基板で 1A を目安とする電流を確保できる電源構成で動作しなければならない | manual:hw-verify（回路図での OTG の HS/FS 結線と VBUS 5V の確認。Issue #7） |
| US-001 | REQ-0026 | USB デバイスが接続された時、システムは VID 0x2ec2 かつ PID 0x0004（Live）のデバイスだけを対象として扱い、PID 0x0006（Live S）や VID 0x1532 の Razer Stream Controller を含むそれ以外のデバイスを対象として扱ってはならない | review:components/loupedeck/loupedeck.c のデバイス表（s_devs）と docs/PROTOCOL.md 1章の突き合わせ（Live S と Razer Stream Controller の行を除く）。現状の main は両方の行を受け付けており、除外は Issue #44 で追跡する |
| US-001 | REQ-0101 | 起動した時、システムは内蔵 EMAC と IP101 PHY で Ethernet リンクを確立し、DHCP で IP アドレスを取得しなければならない | manual:hw-verify（実機での Ethernet リンクと DHCP 取得。ピン照合は Issue #8） |
| US-001 | REQ-0102 | システムは、Ethernet の MDC、MDIO、PHY RST、PHY アドレス、RMII REF_CLK の既定値（GPIO31、GPIO52、GPIO51、アドレス 1、GPIO50）を menuconfig で変更できなければならない | manual:hw-verify（Waveshare ESP32-P4-ETH の回路図との照合と REF_CLK の入出力方向。Issue #8） |
| US-001 | REQ-0201 | システムは、/data/config.json に brightness（0 から 10）、active_page、mqtt.uri、pages（キー index 0 から 11、ノブのハードウェア ID 1 から 6 の cw、ccw、press、ボタン index 0 から 7 の LED 色）を保持しなければならない | test:components/config/test/test_config.c |
| US-001 | REQ-0208 | ページが切り替わった時（スクリプトによる切り替えを含む）、システムは現在のページを SD カードに保存し、再起動後はそのページから再開しなければならない | manual:hw-verify（ボタン操作とスクリプトによるページ切り替え後の再起動で、同じページから再開すること。Issue #15） |
| US-001 | REQ-0301 | キーのタップ、ノブの回転（cw、ccw）と押し込み（press）、ボタンの押下が起きた時、システムは割り当てられたアクションをワーカータスクで実行しなければならない | manual:hw-verify（実機でのキー、ノブ、ボタン操作からのアクション実行。README の実機未検証） |
| US-001 | REQ-0302 | type が http のアクションを実行する時、システムは method、url、body、headers、timeout_ms に従って HTTP リクエストを送り、https の場合は証明書バンドルで検証しなければならない | manual:hw-verify（実機での http と https の実通信。PR #18 の実機未検証項目） |
| US-001 | REQ-0304 | type が mqtt のアクションを実行する時、システムは mqtt.uri のブローカーへ topic、payload、qos、retain に従って送信しなければならない | manual:hw-verify（実機での MQTT 送信。PR #18 の実機未検証項目） |
| US-001 | REQ-0305 | type が wol のアクションを実行する時、システムは指定した MAC アドレスの Wake-on-LAN マジックパケットを UDP ポート 9 で送らなければならない | manual:hw-verify（実機での WoL 送信。PR #18 の実機未検証項目） |
| US-001 | REQ-0306 | type が page のアクションを実行する時、システムは page（index または名前）または delta（+1 または -1）に従ってアクティブなページを実行時に切り替えなければならない | manual:hw-verify（実機でのページ切替） |
| US-001 | REQ-0308 | システムは、1 つのボタンやキーの操作で複数のアクションを順に実行するマクロを設定できなければならない | review:受け入れ条件は実装時に定義する（Issue #32） |
| US-002 | REQ-0101 | 起動した時、システムは内蔵 EMAC と IP101 PHY で Ethernet リンクを確立し、DHCP で IP アドレスを取得しなければならない | manual:hw-verify（実機での Ethernet リンクと DHCP 取得。ピン照合は Issue #8） |
| US-002 | REQ-0103 | 起動してネットワークが利用可能になった時、システムは mDNS で既定のホスト名 loupedeck-standalone を告知し、menuconfig の LDP_HOSTNAME で変更できなければならない | manual:hw-verify（実機で http://loupedeck-standalone.local/ に到達できること） |
| US-002 | REQ-0104 | ブラウザが / にアクセスした時、システムは埋め込みの単一 HTML による Web UI を返し、設定、アイコン、フォント、スクリプトを編集できなければならない | manual:hw-verify（実ブラウザでの Web UI 動作。PR #18 の実機未検証項目） |
| US-002 | REQ-0105 | PUT /api/config を受けた時、システムは設定を検証し、不正であれば 400 とエラー内容を返し、有効であれば保存して画面を再描画しなければならない | test:components/config/test/test_config.c |
| US-002 | REQ-0106 | GET /api/state を受けた時、システムは IP、Loupedeck の接続状態、モデル、ファームウェア、ページ、ヒープ、および storage の状態を返さなければならない | manual:hw-verify（LittleFS のデグレード時の storage 表示。PR #20 の実機未検証項目） |
| US-002 | REQ-0107 | POST /api/actions/test を受けた時、システムはアクションを httpd 上で同期実行せずアクションワーカーに投入し、最大 11 秒だけ結果を待ち、超過した場合は 504 を返さなければならない | manual:hw-verify（ワーカー待ちと 504 応答。PR #20 の実機未検証項目） |
| US-002 | REQ-0108 | POST /api/icons/{name} を受けた時、システムは名前が [A-Za-z0-9_-]{1,32}.rgb565 の規則に合い、ボディが 16200 バイトの RGB565 LE 90x90 生データである場合にだけ保存しなければならない | test:components/config/test/test_config.c |
| US-002 | REQ-0116 | システムは、ネットワーク越しにファームウェアを更新できなければならない | review:受け入れ条件は実装時に定義する（Issue #33。パーティションに約 9MB の余白がある） |
| US-002 | REQ-0201 | システムは、/data/config.json に brightness（0 から 10）、active_page、mqtt.uri、pages（キー index 0 から 11、ノブのハードウェア ID 1 から 6 の cw、ccw、press、ボタン index 0 から 7 の LED 色）を保持しなければならない | test:components/config/test/test_config.c |
| US-003 | REQ-0006 | キー画像を描画する時、システムは RGB565 リトルエンディアンの 90x90 バッファを 1 回の FRAMEBUFF あたり 16200 バイト以下に分割して送り、最後に DRAW を 1 回だけ送らなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（複数 FRAMEBUFF 後の単一 DRAW で全て反映されるか。Issue #6） |
| US-003 | REQ-0020 | キーを描画する時、システムは背景色、アイコン、ラベルの順に合成した 90x90 の RGB565 画像を LVGL v9 でオフスクリーン描画しなければならない | review:CI の firmware ジョブでのビルド確認（PR #17）。描画結果の目視は未実施（hw-verify） |
| US-003 | REQ-0022 | キーに label が設定された時、システムは UTF-8 で 47 バイトまでのラベルを、label_color（#RRGGBB、既定は白）、label_size（small、medium、large が Montserrat 14、20、28 ピクセル、既定は medium）、label_pos（top、center、bottom、既定は center）に従って描画しなければならない | test:components/config/test/test_config.c, manual:hw-verify（色、バイト順、位置、折り返しの目視確認。PR #17 の実機未検証項目） |
| US-003 | REQ-0023 | 再描画を要求された時、システムは背景、アイコン名、ラベル、色、サイズ、位置の署名が変化したキーだけを描画し、署名が同じキーは描画も USB 転送もしてはならない | review:components/render/render.c の署名比較レビュー（PR #17） |
| US-003 | REQ-0024 | /data/fonts/label.ttf が存在する時、システムはそれを LVGL tiny_ttf で 14、20、28 ピクセルの 3 サイズに使い、フォントにない文字は内蔵 Montserrat にフォールバックしなければならない | manual:hw-verify（tiny_ttf での日本語表示、PSRAM 使用量、描画時間。PR #17 の実機未検証項目） |
| US-003 | REQ-0028 | システムは、Loupedeck Live のノブ左右の画面（幅 60 ピクセルの列。60x90 の領域を単位とする）に、キーと同様に画像、ラベル、色を表示できなければならない | manual:hw-verify（左右の画面への画像、ラベル、色の表示。Issue #31） |
| US-004 | REQ-0106 | GET /api/state を受けた時、システムは IP、Loupedeck の接続状態、モデル、ファームウェア、ページ、ヒープ、および storage の状態を返さなければならない | manual:hw-verify（LittleFS のデグレード時の storage 表示。PR #20 の実機未検証項目） |
| US-004 | REQ-0109 | POST /api/storage/format を受けた時、システムはボディが {"confirm":"FORMAT"} であり CSRF ヘッダがある場合にだけフラッシュ（LittleFS）を全消去して初期設定で作り直さなければならない。認証情報（パスワードとAPIトークン）は消去してはならない | manual:hw-verify（esp_littlefs_format の再マウント挙動。PR #20 の実機未検証項目） |
| US-004 | REQ-0203 | config.json がパースまたは検証に失敗した時、システムは旧ファイルを /data/config.json.bad に退避（最新の 1 つだけ保持）してから初期設定を書かなければならない | manual:hw-verify（.bad の退避。LittleFS 経路は PR #20 の実機未検証項目） |
| US-004 | REQ-0204 | LittleFS のマウントに失敗した時、システムは自動フォーマットせず 1 回リトライし、なお失敗した場合は初期設定を RAM 上だけで使って起動を続けなければならない（完全に未書き込みの初回起動パーティションだけは自動でフォーマットする） | manual:hw-verify（マウント失敗時のデグレード動作と空パーティション判定。PR #20 の実機未検証項目） |
| US-004 | REQ-0206 | 設定を保存する時、システムは一時ファイルへ書き込んで同期した後に config.json へ置き換え、書き込み中に電源断や再起動が起きても設定ファイルを壊してはならない | review:components/config/config.c の保存処理（一時ファイルへの書き込み、fsync、rename）, manual:hw-verify（保存中の電源断後に起動できること） |
| US-004 | REQ-0207 | システムは、頻繁に変わる状態（現在のページ、スクリプトのオーバーレイとラベル、スクリプトの保存データ、ログ）を SD カード（SDMMC 4bit）に保存し、config.json とスクリプトは内蔵フラッシュ（LittleFS）に保存したままにしなければならない | manual:hw-verify（Waveshare ESP32-P4-ETH で SD に状態が保存され、内蔵フラッシュに書かれないこと。Issue #29） |
| US-004 | REQ-0209 | SD カードが挿入されていない時、システムは内蔵フラッシュへ状態を書き込まず、本体の画面と Web UI に「SDカードを挿入してください」と表示しなければならない | manual:hw-verify（SD カード未挿入で起動し、本体の画面と Web UI の表示と、内蔵フラッシュに書かれないことを確認する。Issue #29） |
| US-004 | REQ-0210 | SD カードへ状態を書き込む時、システムは一時ファイルを経由して原子的に置き換え、1 秒から 2 秒の間の変更を 1 回の書き込みにまとめなければならない | manual:hw-verify（連続した変更が 1 秒から 2 秒でまとまり、書き込み中の電源断後も状態が壊れないこと。Issue #29） |
| US-005 | REQ-0601 | type が pc のアクションを実行する時、システムは アクションの設定（target、cmd、keys）に従って PC エージェントへコマンドを送り、Berry からも pc.send で同じ操作ができなければならない | test:ホストテストでメッセージの生成と HMAC を検証する（Issue #24 の受け入れ条件） |
| US-005 | REQ-0602 | システムは、PC エージェントを WebSocket のサーバー、本体をクライアントとして JSON メッセージで通信し、mDNS の _ldpagent._tcp でエージェントを検出しなければならない | review:docs/PC_AGENT_PROTOCOL.md に仕様を記載する（Issue #24 の受け入れ条件） |
| US-005 | REQ-0603 | 本体と PC エージェントがペアリングされた時、システムは共有トークンを発行し、各メッセージに HMAC-SHA256 と、リプレイ対策の nonce および時刻を付けなければならない | test:ホストテストで HMAC の検証を行う（Issue #24 の受け入れ条件） |
| US-005 | REQ-0604 | システムは、PC エージェントとして hotkey、text、launch、media、run のコマンドを受け付けて実行しなければならない | test:ペアリング、hotkey、text、media をホストテストまたは結合テストで確認する（Issue #25 の受け入れ条件） |
| US-005 | REQ-0605 | run コマンドを受けた時、システムは設定ファイルに事前登録した ID のコマンドだけを実行し、登録外の ID はエラーで拒否し、任意のコマンドを実行してはならない | test:登録外の ID を指定した run がエラーで拒否され、何も実行されないことをテストする（受け入れ条件。PR #28 で決定） |
| US-005 | REQ-0606 | PC のミュート状態が切り替わった時、システムは 1 秒以内に本体の LVGL キー表示へその状態を反映しなければならない | manual:PC のミュートを切り替えてから 1 秒以内にキーの表示が変わることを実機で確認する（受け入れ条件。PR #28 で決定） |
| US-005 | REQ-0607 | PC エージェントとの接続が切れた時、システムは該当キーに「未接続」を表示し、エージェントが復帰してから 30 秒以内に自動で再接続しなければならない | manual:エージェントを停止してキーが「未接続」になること、再起動後 30 秒以内に自動で再接続することを確認する（受け入れ条件。PR #28 で決定） |
| US-005 | REQ-0610 | システムは、PC エージェントを Rust で実装して pc-agent/ に置き、Windows、macOS、Linux（X11 と Wayland の両方）に対応しなければならない | test:3 OS で CI のビルドとテストが通る（Issue #25 の受け入れ条件） |
| US-005 | REQ-0611 | システムは、PC エージェントとしてタスクトレイ（メニューバー）に常駐して自動起動を設定でき、mDNS の _ldpagent._tcp で自分を告知して本体とのペアリング（トークン表示）ができなければならない | test:ペアリングをホストテストまたは結合テストで確認する（Issue #25 の受け入れ条件） |
| US-005 | REQ-0612 | システムは、PC エージェントの起動時に、macOS でアクセシビリティ権限がない場合はその許可の案内を出し、Linux で input グループに属していない場合は uinput（input グループ）を使うための案内を出さなければならない | manual:macOS で権限なし、Linux で input グループ未所属の状態でエージェントを起動し、案内が表示されることを手動で確認する（受け入れ条件。PR #28 で決定） |
| US-005 | REQ-0613 | システムは、PC エージェントで unsafe を禁止し（OS 連携に必要な最小限は理由をコメントに残して例外とする）、CI で cargo clippy -D warnings、cargo audit、cargo deny を実行しなければならない | review:CI の clippy、cargo audit、cargo deny ジョブ（導入後に定義する） |
| US-005 | REQ-0614 | システムは、PC エージェントとして既定で LAN 内だけで待ち受け、未ペアリングの相手と LAN 外からの接続を拒否しなければならない | test:未ペアリングの相手と LAN 外からの接続が拒否されることをホストテストまたは結合テストで確認する（受け入れ条件。PR #28 で決定） |
| US-005 | REQ-0615 | システムは、PC エージェントとして GitHub Releases から更新を取得し、ed25519（minisign）の署名の確認に成功した場合にのみ差し替え、失敗した場合は更新を拒否しなければならない | test:署名の確認に失敗したら更新を拒否するテスト（Issue #25 の受け入れ条件） |
| US-005 | REQ-0616 | システムは、PC エージェントの配布物を CI でビルドして更新用の署名（minisign。OS の署名と公証とは別）を付け、GitHub Releases に添付しなければならない | review:Release の署名付き配布物の確認（cargo-dist を検討中。検証手段は導入時に定義する） |
| US-005 | REQ-0630 | システムは、pc アクションの送り先として kvm:<name> を扱い、自作の ESP32-P4 KVM（USB HID として PC に接続）経由でキー入力やメディア操作を送れなければならない | review:保留中のため検証手段は未定義（KVM 側のコマンド API が未定。必要になった時点で定義する。Issue #27） |
| US-005 | REQ-0631 | システムは、PC エージェントを当面は個人用として OS の署名なし（macOS の Apple 署名と公証、Windows の署名は行わない）で配布し、Linux では自己更新だけを提供しなければならない | review:Release の配布物に OS の署名がないことと、Linux が自己更新だけであることの確認（Issue #25） |
| US-005 | REQ-0632 | システムは、Windows の PC エージェントから管理者権限（昇格）で動作するウィンドウへのキー入力を対象外とし、送出を保証してはならない | review:エージェントの利用者向け文書に対象外であることを記載する（Issue #25） |
| US-007 | REQ-0025 | フォントがアップロードされた時、システムはサイズが 1KB 以上 3MB 以下であること、TrueType アウトライン（glyf と loca）であること、参照オフセットがすべて範囲内であること、描画と同じローダで試行パースが通ることを確認し、通らなければ 400 を返さなければならない | test:components/render/test/test_ttf_check.c, test:components/webui/test/test_webui_util.c |
| US-007 | REQ-0110 | POST、PUT、DELETE を受けた時、システムは X-LD-Request ヘッダ（値 1）を必須とし、無い場合は 403 を返し、さらに Origin ヘッダがある場合は Host と一致しなければ（Origin が null の場合を含め）403 を返さなければならない | test:components/webui/test/test_webui_util.c |
| US-007 | REQ-0113 | システムは、ブラウザにはパスワードとセッション Cookie を、それ以外のクライアントには名前付き API トークン（Authorization Bearer）を求め、未認証の要求による設定変更と保護された API の利用を拒否しなければならない。認証なしで受け付けるのは GET /、GET /api/health、GET /api/auth/status だけとし、ログインとログアウトは CSRF 検査だけで受け付け、読み取り（GET）を含むそれ以外のすべての API を認証必須としなければならない。Bearer で認証され、かつ我々のセッション Cookie を伴わない要求は、REQ-0110 の X-LD-Request と Origin の検査の対象外としなければならない | test:ホストテストで、未認証・不正 Cookie・不正トークンの要求が、公開 3 エンドポイントを除くすべての API（読み取りを含む）で拒否されること、ログイン・ログアウトが CSRF 検査だけで受け付けられること、Bearer のみの要求が X-LD-Request / Origin 検査を免除され Cookie を伴う要求は免除されないことを確認する（PR #42 の auth_decide）。PR #42 のマージ後に実在するテストファイルへの参照へ置き換える |
| US-007 | REQ-0114 | 認証が導入された時、システムはスクリプトの保存、削除、リロードと safe mode の解除を認証必須にしなければならない | review:認証導入後に未認証でのスクリプト保存・削除・リロード・safe mode 解除が拒否されることを確認する。Issue #21 |
| US-007 | REQ-0420 | システムは、スクリプトから file、os、sys、共有ライブラリ、バイトコードの読み書きを使えないようにし、使えるモジュールを限定しなければならない | test:components/script/test/host_hardening.c |
| US-008 | REQ-0007 | Loupedeck Live でキーのタッチ、ノブの回転と押し込み、ボタンの押下が起きた時、システムはそれぞれをイベントとしてデコードしなければならない | test:components/loupedeck/test/test_proto.c |
| US-008 | REQ-0401 | システムは、Berry を組み込み、ノブ、ボタン、タッチ、HTTP の結果に応じた処理とキー表示の更新をスクリプトで記述できなければならない | test:components/script/test/host_smoke.c, manual:hw-verify（実機での script タスク、PSRAM 使用量、GC 負荷。PR #18 の実機未検証項目） |
| US-008 | REQ-0403 | システムは、Berry VM を専用の script タスクだけが操作する構成とし、USB とイベントループ側は待ち時間 0 のキュー投入だけを行い、キューが満杯の時は破棄してログに警告し、ハンドラのないイベントは投入してはならない | test:components/script/test/host_smoke.c, manual:hw-verify（script_task.c のキュー配線は実機で確認。docs/TESTING.md 2章） |
| US-008 | REQ-0416 | スクリプトに on_button、on_knob、on_knob_press、on_touch、on_page、on_tick が定義されている時、システムは対応するイベントでそれを呼び、ld（label、bg、redraw、button_color、vibrate、page、brightness、log、tick、millis、include）と net（http、mqtt、wol）を提供し、設定済みのアクションも抑止せず両方を実行しなければならない | test:components/script/test/host_smoke.c |
| US-008 | REQ-0417 | type が script のアクションを実行する時、システムはグローバル関数 fn を最大 8 個の args で呼び、POST /api/actions/test の場合のみ結果を待って、関数が未定義、例外、強制停止なら 502 とその理由を返さなければならない | test:components/script/test/host_smoke.c |
| US-008 | REQ-0418 | システムは、スクリプトの一覧、取得、保存（32KB まで）、削除、reload を REST API で提供し、直近 64 行の print とエラーを GET /api/scripts/log で返さなければならない | manual:hw-verify（実ブラウザでのスクリプトタブ。PR #18 の実機未検証項目） |
| US-008 | REQ-0421 | システムは、スクリプトのオーバーレイとラベル、スクリプトの保存データ、ログを SD カードに保存し、内蔵フラッシュへは書き込まないようにしなければならない（スクリプト本体は内蔵フラッシュに置く） | manual:hw-verify（オーバーレイ、保存データ、ログが SD に残り、内蔵フラッシュに書かれないこと。Issue #29） |
| US-009 | REQ-0402 | システムは、Berry を upstream master のコミット 9f6fbc9 に固定した git submodule として取り込まなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0403 | システムは、Berry VM を専用の script タスクだけが操作する構成とし、USB とイベントループ側は待ち時間 0 のキュー投入だけを行い、キューが満杯の時は破棄してログに警告し、ハンドラのないイベントは投入してはならない | test:components/script/test/host_smoke.c, manual:hw-verify（script_task.c のキュー配線は実機で確認。docs/TESTING.md 2章） |
| US-009 | REQ-0404 | システムは、Berry VM のヒープを PSRAM のみから確保し、menuconfig の LDP_SCRIPT_HEAP_MAX_KB（既定 2048KB）を超える場合は確保に失敗させて memory_error としなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0405 | システムは、script タスクのスタックを 32768 バイト以上とし、アロケータがタスクスタックの残りを監視して残り 8KB を切った時は確保に失敗させて memory_error に変換しなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0406 | スクリプトが ld.include を呼ぶ時、システムはネストを 4 段までに制限し、超える場合は include_error としなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0408 | スクリプトのハンドラが LDP_SCRIPT_BUDGET_MS（既定 3000 ミリ秒、net.http の待ち時間は数えない）を超えた時、システムは VM のハートビートで timeout_error を投げ、期限を過ぎている間はハートビートのたびに再度投げなければならない | test:components/script/test/host_hardening.c, test:components/script/test/host_smoke.c |
| US-009 | REQ-0409 | ハンドラが期限から 500 ミリ秒たっても戻らない時、システムは VM が最上位の保護呼び出しへ longjmp で強制的に戻って VM を破棄し、main.be を自動で再読込しなければならない（2 回連続した場合と main.be の読み込み中に起きた場合は再読込せずセーフモードへ移行する） | test:components/script/test/host_hardening.c, manual:hw-verify（強制停止からの復帰。README のステータス節の実機未検証項目） |
| US-009 | REQ-0410 | ハンドラがネイティブ呼び出しで強制停止後も戻らない時、システムは監視タイマーで理由をログに残して esp_restart し、次の起動をセーフモードにしなければならない（net.http 実行中は猶予を 60 秒に延ばす） | manual:hw-verify（esp_restart フォールバックは実機のみで確認。docs/TESTING.md 2章） |
| US-009 | REQ-0411 | 前回の起動が panic またはウォッチドッグでスクリプト実行中に落ちた時、または強制停止が繰り返された時、システムは main.be を自動で読み込まず、Web UI と API を先に起動し、POST /api/scripts/reload または POST /api/scripts/safe_mode/clear で解除できなければならない | test:components/script/test/host_hardening.c, manual:hw-verify（RTC_NOINIT と NVS によるセーフモードは実機未検証。README のステータス節） |
| US-009 | REQ-0412 | VM を破棄する（reload または強制停止）時、システムはスクリプトが定義した deinit を呼び出してはならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0413 | スクリプトが net.http を呼ぶ時、システムは timeout_ms（既定 5 秒、最大 15 秒）をリクエスト全体の期限として使い、使い捨ての補助タスクで実行し、同時に存在する補助タスクを 2 つまでとし、超える場合は即座に error が busy の結果を返し、期限後に完了した結果は成功として返さず timeout にしなければならない | manual:hw-verify（net.http の実通信と期限。ホストでは実行できず、ファームウェアのビルドでのみ検証。README のスクリプト節） |
| US-009 | REQ-0414 | slow-drip サーバーに対して net.http を呼んだ時、システムは全体の締め切り時間を超えた補助タスクの占有を解放し、以後の net.http が busy を返し続けないようにしなければならない | manual:hw-verify（実機で slow-drip サーバーを使った検証。Issue #22） |
| US-009 | REQ-0415 | スクリプトが ld または net の関数を呼ぶ時、システムは個数や型が合わない場合に type_error、値が範囲外（色が #RRGGBB でない、qos が 0 から 2 でない、整数が 32bit 外）の場合に value_error を呼び出しごとに返さなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0420 | システムは、スクリプトから file、os、sys、共有ライブラリ、バイトコードの読み書きを使えないようにし、使えるモジュールを限定しなければならない | test:components/script/test/host_hardening.c |
| US-009 | REQ-0422 | スクリプトが json.dump を呼ぶ時、システムは事前に値の木を走査してネスト 32 段超（循環を含む）、走査 8192 値超、list、map、スカラー以外のインスタンスを value_error で拒否し、第 2 引数が文字列か数値でない場合も value_error で拒否し、json.load の文字列もネスト 32 段超を value_error で拒否しなければならない | test:components/script/test/host_hardening.c |
| US-010 | REQ-0012 | システムは、ESP-IDF v5.4.1 以上を使い、ターゲット esp32p4 でビルドできなければならない | review:CI の firmware ジョブ（.github/workflows/build.yml、PR #16） |
| US-010 | REQ-0205 | システムは、managed component を idf_component.yml で CI が解決した版に ~x.y.z（パッチ範囲）で固定しなければならない | review:CI の firmware ジョブでのコンポーネント解決（PR #16）と dependencies-lock artifact（PR #19） |
| US-010 | REQ-0419 | システムは、Berry の定数テーブルを tools/coc でビルド時に生成し、生成物をコミットせず submodule を無改変のままにしなければならない | test:components/script/test/run_host_test.sh |
| US-010 | REQ-0501 | プッシュまたはプルリクエストが行われた時、システムは、CI で espressif/idf:v5.4.1 コンテナで esp32p4 向けにビルドし、bin、bootloader、partition table を artifact として保存しなければならない | review:.github/workflows/build.yml の firmware ジョブ |
| US-010 | REQ-0502 | システムは、自前コンポーネント（main、loupedeck、netif_eth、config、actions、render、webui、script）を -Wall -Wextra -Werror と、-Werror=deprecated-declarations、-Werror=unused-function、-Werror=unused-variable、-Werror=unused-but-set-variable でビルドしなければならない（Berry 本体、LVGL、managed components は対象外） | review:cmake/ld_strict.cmake と CI の firmware ジョブ（PR #19） |
| US-010 | REQ-0503 | システムは、CI のビルドログに自前ソースパスの warning が含まれる場合に失敗しなければならない | review:.github/workflows/build.yml の「Fail on warnings from our sources」ステップ（PR #19） |
| US-010 | REQ-0504 | ホストテストを実行する時、システムは、CI で全テストを -Wall -Wextra -Werror でビルドし、config と web UI の堅牢化テストおよびスクリプトの悪性スクリプトテストを ASan と UBSan 付きでも実行しなければならない | review:.github/workflows/build.yml の host-tests ジョブと scripts/host_tests_hardening.sh（PR #20）, test:scripts/host_tests_hardening.sh |
| US-010 | REQ-0505 | ホストテストのカバレッジを計測する時、システムは、loupedeck と script の対象ファイルの合計行カバレッジが LD_COV_MIN_LINE（既定 92%）未満であれば CI を失敗させなければならない | test:scripts/host_coverage.sh, review:CI の host-tests ジョブ（gcovr の HTML は artifact coverage-html に保存） |
| US-010 | REQ-0506 | システムは、CI が解決した dependencies.lock を artifact dependencies-lock として保存しなければならない | review:.github/workflows/build.yml の「Collect dependency lock」ステップ（PR #19） |
| US-010 | REQ-0507 | システムは、プロトコル層（ld_proto.c）を WebSocket プレフィックスの境界長、不正パケット、全チャンク分割、混在ストリームの表駆動テストで検証しなければならない | test:components/loupedeck/test/test_proto.c |
| US-010 | REQ-0613 | システムは、PC エージェントで unsafe を禁止し（OS 連携に必要な最小限は理由をコメントに残して例外とする）、CI で cargo clippy -D warnings、cargo audit、cargo deny を実行しなければならない | review:CI の clippy、cargo audit、cargo deny ジョブ（導入後に定義する） |
| US-011 | REQ-0004 | ペイロード長が 125 バイトを超える送信の時、システムは 14 バイトの長形式 WebSocket 風プレフィックスを付与しなければならない | test:components/loupedeck/test/test_proto.c, manual:hw-verify（デバイスが 126 から 255 バイトの長形式を受け付けるか。Issue #5） |
| US-011 | REQ-0005 | USB からの受信データが任意のチャンクに分割されて届く時、システムは 0x82 区切りのフレームを正しく再構成し、先頭のゴミを破棄しなければならない | test:components/loupedeck/test/test_proto.c |
| US-011 | REQ-0008 | USB の受信コールバックが呼ばれた時、システムはイベントを esp_event_post に待ち時間 0 で投入するだけとし、ブロックしてはならない | review:components/loupedeck/loupedeck.c のコールバック実装レビュー（ブロッキング呼び出しがないこと） |
| US-011 | REQ-0009 | CDC_ACM_HOST_ERROR が発生した時、または ack のタイムアウトや送信失敗が 3 回連続した時、システムは接続を切断扱いにして再接続しなければならない | manual:hw-verify（CDC_ACM_HOST_ERROR と ack 連続失敗後の close から再 open の復帰。PR #20 の実機未検証リスク） |
| US-011 | REQ-0010 | コマンドの応答を受けた時、システムは transaction id が一致する ack のみを受理し、遅れて届いた古い ack を破棄しなければならない | manual:hw-verify（遅延 ack の誤マッチ防止。README の堅牢化の実機未検証項目） |
| US-011 | REQ-0021 | システムは、LVGL を UI タスクからのみ内部ミューテックス経由で同期的に呼び出し、USB コールバックから呼び出してはならない | review:components/render/render.c の呼び出し元レビュー（PR #17） |
| US-011 | REQ-0025 | フォントがアップロードされた時、システムはサイズが 1KB 以上 3MB 以下であること、TrueType アウトライン（glyf と loca）であること、参照オフセットがすべて範囲内であること、描画と同じローダで試行パースが通ることを確認し、通らなければ 400 を返さなければならない | test:components/render/test/test_ttf_check.c, test:components/webui/test/test_webui_util.c |
| US-011 | REQ-0107 | POST /api/actions/test を受けた時、システムはアクションを httpd 上で同期実行せずアクションワーカーに投入し、最大 11 秒だけ結果を待ち、超過した場合は 504 を返さなければならない | manual:hw-verify（ワーカー待ちと 504 応答。PR #20 の実機未検証項目） |
| US-011 | REQ-0108 | POST /api/icons/{name} を受けた時、システムは名前が [A-Za-z0-9_-]{1,32}.rgb565 の規則に合い、ボディが 16200 バイトの RGB565 LE 90x90 生データである場合にだけ保存しなければならない | test:components/config/test/test_config.c |
| US-011 | REQ-0111 | JSON ボディ（/api/config、/api/actions/test、/api/storage/format）または起動時の config.json を読む時、システムはパース前に括弧のネスト深さを反復的に走査し、16 段を超える場合は 400 を返さなければならない | test:components/config/test/test_config.c |
| US-011 | REQ-0112 | ボディの受信中に無通信が 10 秒を 3 回連続した時、またはボディ全体が 30 秒（フォントは 120 秒）を超えた時、システムは受信を中断して 408 と Connection close を返さなければならない | test:components/webui/test/test_webui_util.c |
| US-011 | REQ-0202 | 設定を保存または読み込む時、システムは色、アイコン名、ラベル、ページ数（最大 16）、index の重複を検証し、不正な設定を適用してはならない | test:components/config/test/test_config.c |
| US-011 | REQ-0303 | http アクションに timeout_ms が指定された時、システムは最大 10000 ミリ秒に丸め、未指定の場合は 5000 ミリ秒を使わなければならない | manual:hw-verify（アクションワーカーでの実行。PR #20 の実機未検証項目） |
| US-011 | REQ-0307 | システムは、mqtt アクション用のミューテックスを遅延生成せず actions_init で生成しなければならない | review:components/actions の actions_init 実装レビュー（PR #20） |
| US-011 | REQ-0504 | ホストテストを実行する時、システムは、CI で全テストを -Wall -Wextra -Werror でビルドし、config と web UI の堅牢化テストおよびスクリプトの悪性スクリプトテストを ASan と UBSan 付きでも実行しなければならない | review:.github/workflows/build.yml の host-tests ジョブと scripts/host_tests_hardening.sh（PR #20）, test:scripts/host_tests_hardening.sh |
| US-011 | REQ-0507 | システムは、プロトコル層（ld_proto.c）を WebSocket プレフィックスの境界長、不正パケット、全チャンク分割、混在ストリームの表駆動テストで検証しなければならない | test:components/loupedeck/test/test_proto.c |
| US-012 | REQ-0013 | システムは、チップリビジョン v3.x の ESP32-P4 で動作させる場合に ESP-IDF 5.5 以降でビルドできることを確認しなければならない | manual:hw-verify（使用チップのリビジョン確認と ESP-IDF 5.5 でのビルド確認。Issue #9） |
| US-012 | REQ-0027 | システムは、PSRAM を 200MHz の HEX モードで動作させ（ESP-IDF v5.4.1 では CONFIG_IDF_EXPERIMENTAL_FEATURES=y と CONFIG_SPIRAM_SPEED_200M=y を明示する。v6.0.1 では 200MHz が既定）、Waveshare ESP32-P4-ETH（チップリビジョン v1.3）に合わせて CONFIG_ESP32P4_REV_MIN_100=y を設定し、CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y はそれを持つ IDF（v6.0.1。PR #40 で更新中、未マージ）への更新時に設定しなければならない | review:.github/workflows/build.yml の「Assert chip revision / PSRAM config in generated sdkconfig」ステップで、生成された sdkconfig の PSRAM 設定とチップリビジョン設定を確認する, manual:hw-verify（本ファームで 200MHz HEX を有効にして 48 時間以上の連続動作を確認する。Issue #10） |
| US-012 | REQ-0508 | システムは、実機でしか確認できない項目を README の「ステータス / 未検証事項」と、ソース中の VERIFY コメントおよび GitHub Issue（hw-verify）に記録し続けなければならない | review:README.md の未検証事項節と Issue #1 から #10 の棚卸し（リリース前） |
| US-013 | REQ-0113 | システムは、ブラウザにはパスワードとセッション Cookie を、それ以外のクライアントには名前付き API トークン（Authorization Bearer）を求め、未認証の要求による設定変更と保護された API の利用を拒否しなければならない。認証なしで受け付けるのは GET /、GET /api/health、GET /api/auth/status だけとし、ログインとログアウトは CSRF 検査だけで受け付け、読み取り（GET）を含むそれ以外のすべての API を認証必須としなければならない。Bearer で認証され、かつ我々のセッション Cookie を伴わない要求は、REQ-0110 の X-LD-Request と Origin の検査の対象外としなければならない | test:ホストテストで、未認証・不正 Cookie・不正トークンの要求が、公開 3 エンドポイントを除くすべての API（読み取りを含む）で拒否されること、ログイン・ログアウトが CSRF 検査だけで受け付けられること、Bearer のみの要求が X-LD-Request / Origin 検査を免除され Cookie を伴う要求は免除されないことを確認する（PR #42 の auth_decide）。PR #42 のマージ後に実在するテストファイルへの参照へ置き換える |
| US-013 | REQ-0114 | 認証が導入された時、システムはスクリプトの保存、削除、リロードと safe mode の解除を認証必須にしなければならない | review:認証導入後に未認証でのスクリプト保存・削除・リロード・safe mode 解除が拒否されることを確認する。Issue #21 |
| US-013 | REQ-0115 | システムは、スクリプト機能を Kconfig の CONFIG_LDP_SCRIPT_ENABLE と実行時のフラグで無効にできなければならない | review:無効化時にスクリプトの実行と API が利用できないことを確認する。Issue #21 |
| US-014 | REQ-0633 | システムは、PC エージェントのイベントに応じて、本体のキー（90x90）とノブ横の画面（60x90）の画像、ラベル、色を書き換えられなければならず、書き換えは設定ファイルのルールとコマンドの両方で指定でき、画像は PC 側で対象の大きさに合わせて分割して送らなければならない | test:設定ファイルのルールとコマンドの両方で画像、ラベル、色が書き換わることをホストテストまたは結合テストで確認する（Issue #35） |
| US-014 | REQ-0634 | PC エージェントが本体の UI を書き換えた時、システムは 1 秒以内に表示へ反映し、接続が切れた時は設定どおりの表示に戻さなければならない | manual:送信から 1 秒以内に表示が変わることと、切断で設定どおりの表示に戻ることを実機で確認する（Issue #35） |
| US-014 | REQ-0635 | システムは、PC エージェントからの UI の書き換えのうち、不正な画像を含むものと未ペアリングの相手からのものを拒否しなければならない | test:不正な画像と未ペアリングの相手からの書き換えが拒否されることをホストテストまたは結合テストで確認する（Issue #35） |
| US-015 | REQ-0113 | システムは、ブラウザにはパスワードとセッション Cookie を、それ以外のクライアントには名前付き API トークン（Authorization Bearer）を求め、未認証の要求による設定変更と保護された API の利用を拒否しなければならない。認証なしで受け付けるのは GET /、GET /api/health、GET /api/auth/status だけとし、ログインとログアウトは CSRF 検査だけで受け付け、読み取り（GET）を含むそれ以外のすべての API を認証必須としなければならない。Bearer で認証され、かつ我々のセッション Cookie を伴わない要求は、REQ-0110 の X-LD-Request と Origin の検査の対象外としなければならない | test:ホストテストで、未認証・不正 Cookie・不正トークンの要求が、公開 3 エンドポイントを除くすべての API（読み取りを含む）で拒否されること、ログイン・ログアウトが CSRF 検査だけで受け付けられること、Bearer のみの要求が X-LD-Request / Origin 検査を免除され Cookie を伴う要求は免除されないことを確認する（PR #42 の auth_decide）。PR #42 のマージ後に実在するテストファイルへの参照へ置き換える |
| US-015 | REQ-0636 | パスワードが未設定の時、システムは初回設定画面を表示し、パスワード設定 API 以外の保護された操作のうち、未認証の要求を拒否しなければならない。有効な API トークンによる要求は、パスワードが未設定の間も受け付けなければならない（物理リセット後もコンテナ側の自動化を止めないため。REQ-0642、US-017）。パスワード設定 API はパスワードが未設定の間だけ、本体の画面に表示した 6 桁の一時コード（起動ごと・設定完了ごと・物理リセットごとに作り直し、5 回誤ると別のコードに入れ替え、誤入力は REQ-0639 と同じ待ち時間に加算する）が一致した場合に限り受け付けなければならない | test:ホストテストで、未設定時に未認証の保護 API が拒否され有効なトークンは受け付けられること、一時コードが無い・違う設定要求と試行回数超過が拒否されること、設定済み時にパスワード設定 API が拒否されることを確認する |
| US-015 | REQ-0637 | システムは、12 文字以上 128 文字以下で、半角の英数字と記号（0x21〜0x7E）だけからなるパスワードを受け付け、それ以外（スペース、日本語を含む非 ASCII、制御文字）を理由を示して拒否しなければならない。複雑さ（文字種の混在）は検査してはならない | test:ホストテストで、11 文字・12 文字・128 文字・129 文字、スペース、非 ASCII、制御文字の境界をサーバー側の検査で確認する, manual:hw-verify（実ブラウザでの入力欄のブラウザ側検査。拒否理由が表示されること） |
| US-015 | REQ-0638 | システムは、パスワードを PBKDF2-HMAC-SHA256（16 バイト以上のランダムな salt と、100,000 回以上でレコードごとに記録された反復回数）で、API トークンを SHA-256 ハッシュで保存し、平文を保存・ログ出力・エクスポートしてはならない。認証情報は config.json と分けて NVS（LittleFS の外）にアトミックに保存し、ストレージ初期化 API（REQ-0109）で消えないようにし、比較は定数時間で行わなければならない | test:ホストテストで、保存レコードに平文が含まれないこと、レコード破損時の扱い、アトミック保存の失敗時の扱い、ストレージ初期化後も認証情報が残り未認証で設定できないことを確認する |
| US-015 | REQ-0639 | ログインの失敗が続いた時、システムは次の試行を受け付けるまでの待ち時間を、送信元 IP ごと（許容 2 回、その後 1 秒から倍々、上限 5 分）と全体（許容 9 回、その後 1 秒から倍々、上限 1 分）の 2 段で延ばさなければならない。待ち中の要求は資格情報を検証せず、429 と Retry-After を返さなければならない | test:ホストテストで、IP 別と全体それぞれの許容回数・待ち時間の増え方・上限、待ち中の 429 と Retry-After、成功後のリセット、一時コードの誤入力の加算を確認する |
| US-015 | REQ-0640 | システムは、256bit の乱数のセッション ID を HttpOnly、SameSite=Strict、Path=/ の Cookie で発行し、無操作 2 時間と発行から最長 12 時間の有効期限、同時 8 セッションまでの上限（超過時は最後の利用が最も古いものを破棄）、ログアウト、再起動時の破棄、パスワード変更時の全セッション破棄を行わなければならない。パスワード変更には現在のパスワードを求め、Cookie で認証した変更操作には既存の Origin 検査を続けなければならない | test:ホストテストで、無操作期限と最長期限での失効、9 件目の発行時に最も古いセッションが破棄されること、ログアウト、パスワード変更後のセッション無効化、Origin 不一致の拒否を確認する |
| US-015 | REQ-0643 | システムは、パスワード、セッション Cookie、API トークンを含む要求を HTTPS（TLS）による暗号化された通信で受け付けられなければならない | review:受け入れ条件（証明書の扱い、HTTP の扱い）は実装時に定義する。Issue #14 |
| US-016 | REQ-0113 | システムは、ブラウザにはパスワードとセッション Cookie を、それ以外のクライアントには名前付き API トークン（Authorization Bearer）を求め、未認証の要求による設定変更と保護された API の利用を拒否しなければならない。認証なしで受け付けるのは GET /、GET /api/health、GET /api/auth/status だけとし、ログインとログアウトは CSRF 検査だけで受け付け、読み取り（GET）を含むそれ以外のすべての API を認証必須としなければならない。Bearer で認証され、かつ我々のセッション Cookie を伴わない要求は、REQ-0110 の X-LD-Request と Origin の検査の対象外としなければならない | test:ホストテストで、未認証・不正 Cookie・不正トークンの要求が、公開 3 エンドポイントを除くすべての API（読み取りを含む）で拒否されること、ログイン・ログアウトが CSRF 検査だけで受け付けられること、Bearer のみの要求が X-LD-Request / Origin 検査を免除され Cookie を伴う要求は免除されないことを確認する（PR #42 の auth_decide）。PR #42 のマージ後に実在するテストファイルへの参照へ置き換える |
| US-016 | REQ-0638 | システムは、パスワードを PBKDF2-HMAC-SHA256（16 バイト以上のランダムな salt と、100,000 回以上でレコードごとに記録された反復回数）で、API トークンを SHA-256 ハッシュで保存し、平文を保存・ログ出力・エクスポートしてはならない。認証情報は config.json と分けて NVS（LittleFS の外）にアトミックに保存し、ストレージ初期化 API（REQ-0109）で消えないようにし、比較は定数時間で行わなければならない | test:ホストテストで、保存レコードに平文が含まれないこと、レコード破損時の扱い、アトミック保存の失敗時の扱い、ストレージ初期化後も認証情報が残り未認証で設定できないことを確認する |
| US-016 | REQ-0641 | システムは、呼び出し元ごとに名前付きの API トークンを発行し、発行時に一度だけ表示し、名前・作成日時・最終使用日時を一覧で示し、トークンを個別に無効化できなければならない。トークンは 256bit 以上の乱数とし、保持できるのは 8 個まで、名前は 32 バイト（UTF-8）までとしなければならない。トークンの発行・一覧・無効化とパスワード変更は、パスワードでログインしたセッションだけに許し、Bearer では拒否しなければならない | test:ホストテストで、発行、一覧、最終使用日時の更新、無効化後の拒否、9 個目の発行の拒否、Bearer でのトークン管理 API とパスワード変更の拒否を確認する |
| US-016 | REQ-0643 | システムは、パスワード、セッション Cookie、API トークンを含む要求を HTTPS（TLS）による暗号化された通信で受け付けられなければならない | review:受け入れ条件（証明書の扱い、HTTP の扱い）は実装時に定義する。Issue #14 |
| US-017 | REQ-0642 | 起動または Loupedeck の接続から 60 秒以内に、右端の丸ボタン（ハードウェア ID 0x0e、index 7）が 10 秒間押し続けられ、その後 15 秒以内に画面の確認で同じボタンが再度押された時、システムはパスワードと全ブラウザセッションを消去し初回設定状態に戻らなければならない。API トークン、設定、スクリプトは保持しなければならない。時間窓の間とリセット操作中は、そのボタンに割り当てたアクションを実行してはならない。ネットワーク越しのリセット手段を提供してはならない | test:ホストテストで、時間窓、長押し、確認、取り消し、トークン保持を確認する, manual:hw-verify（実機で右端の丸ボタンの長押し・画面表示・リセット後の初回設定とトークン保持を確認する。US-012 の実機検証一覧に追加） |

## ストーリー未紐付けの有効要求

- なし

## カバレッジ

- 検証手段が定義された有効要求: 70/70（100%）
