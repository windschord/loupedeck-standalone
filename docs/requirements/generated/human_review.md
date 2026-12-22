# 人の判断が要る箇所（自動生成 / 手で編集しないこと）

要求の欠落と検証不能は機械で確定できないため、ここに挙げた項目を人が確認・承認する。

| 分類 | 対象 | 内容 |
|------|------|------|
| 未確認 | REQ-0001 | manual(実機に Loupedeck Live を接続し GET /api/state の接続状態を確認する, device) 未確認 |
| 未確認 | REQ-0003 | manual(実機で Loupedeck を抜き差しし、再接続後にキー表示が復帰することを確認する, device) 未確認 |
| 未確認 | REQ-0004 | manual(実機でキー操作を行い、HTTP / MQTT / WoL / page の各アクションの外部への効果を確認する, device) 未確認 |
| 未確認 | REQ-0006 | manual(実機で config.json を壊して起動し、.bad の退避と /api/state の storage を確認する, device) 未確認 |
| 未確認 | REQ-0008 | manual(実機を LAN に接続し http://loupedeck-standalone.local/ の表示を確認する, device) 未確認 |
| 未確認 | REQ-0009 | manual(実機で curl により各エンドポイントの応答を確認する, device) 未確認 |
| 未確認 | REQ-0012 | acceptance(実機で設定したラベル・アイコン・背景色のキー表示を目視する, device) 未確認 |
| 未確認 | REQ-0014 | manual(実機でスクリプトを実行し ld / net の効果を確認する, device) 未確認 |
| 未確認 | REQ-0016 | manual(実機でスクリプト実行中に panic させ、次回起動のセーフモードと解除を確認する, device) 未確認 |
| 要求の確定待ち | REQ-0020 | draft のまま。active にするか判断が必要 |
| 要求の確定待ち | REQ-0021 | draft のまま。active にするか判断が必要 |
| 未確認 | REQ-0022 | manual(実機で SD カードを抜いて起動し、Web UI に接続できないことと、カードを挿すと自動で再起動して通常の画面になることを確認する, device) 未確認 |
| 未確認 | REQ-0023 | manual(実機で SD カードなし・exFAT のカード・FAT32 のカードの3通りで起動し、キーの表示を確認する, device) 未確認 |
| 未確認 | REQ-0024 | manual(実機で設定の保存中に電源を抜くことを10回繰り返し、毎回起動して設定が残ることを確認する, device) 未確認 |
| 未確認 | REQ-0025 | manual(実機で動作中に SD カードを抜いて Web UI から保存し、エラーの後にキーへ挿入のお願いが出ることを確認する, device) 未確認 |
| 未確認 | REQ-0026 | manual(以前のファームウェアで設定した実機を更新し、空の SD カードを挿して起動し、設定・アイコン・フォント・スクリプトが同じであることを確認する, device) 未確認 |
| 未確認 | REQ-0026 | manual(実機で引き継ぎの途中にカードの空きをなくして失敗させ、main.be が動かずスクリプトのログに理由が出ることと、空きを作った次の起動で引き継ぎが終わることを確認する, device) 未確認 |
| 検証手段の確認 | REQ-0027 | review(components と main で LittleFS・NVS・esp_partition への書き込みが script_task.c のセーフモードの印と crashlog.c の要点だけであることをコードで確認する) 形だけでなく、要求を確かめる手段になっているか |
| 未確認 | REQ-0028 | manual(実機で設定を12回変更して保存し、Web UI の履歴に10件だけ日時付きで並ぶことを確認する, device) 未確認 |
| 未確認 | REQ-0029 | manual(実機で Web UI の履歴から前の設定に戻し、キーの表示が変わることと、戻す前の設定が履歴に増えることを確認する, device) 未確認 |
| 未確認 | REQ-0030 | manual(実機で異常終了・ウォッチドッグ・スクリプトの停止不能を起こし、report.txt のアドレスを同じビルドの ELF で行番号に戻せることを確認する, device) 未確認 |
| 未確認 | REQ-0031 | manual(実機でスクリプトのエラーを起こし、再起動の後も SD カードの script.log にエラーと traceback が残ることを確認する, device) 未確認 |
