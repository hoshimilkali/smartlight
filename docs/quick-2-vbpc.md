# VB6816D の書き替え (簡略版) 第 2 部: PC の USB で読み書き (vbpc)

[第 1 部](quick-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、PC の USB から読み書きする手順の要点です。

- 説明と表示の例、困ったときの表は [詳しい版の第 2 部](guide-2-vbpc.md) にあります
- 電源は PC の USB だけから供給します。本製品は Raspberry Pi の線から外しておきます
- vbpc の表示は、Windows の表示言語が日本語なら日本語、それ以外では英語です (`$env:VB_LANG="en"` で英語にできます)

## 3. PC の USB で読み書き (vbpc)

### 3.1 用意するもの

- Windows 11 の PC
- ファイル: GitHub のこのリポジトリの vbpc.exe と b1_fw7.jlp を、PC の C:\vb6816d に置きます
- 第 1 部でコピーした `origin_<BTIF>.bin` を、C:\vb6816d\backup\ に置きます

### 3.2 読み書き

本製品を PC に差すと、モニタが**約 3 秒だけ** COM ポートになります。**先に vbpc を起動し、そのあと本製品を差す (差し直す)** 順にします。
差した直後に LED が 1 回点滅すれば、モニタが動いて USB がつながっています。点滅しなければ、USB のつなぎ方を確かめてください。USB 3 の青いポートに直接差すとつながらないことがあります。そのときは延長ケーブルを通すか、黒いポートに差してください。
vbpc がポートを閉じると、10 秒後に本製品は普段どおり起動します。

```powershell
PS C:\vb6816d> Unblock-File .\vbpc.exe
PS C:\vb6816d> .\vbpc.exe status
PS C:\vb6816d> .\vbpc.exe id
PS C:\vb6816d> .\vbpc.exe read 0 0x80000 a.bin
PS C:\vb6816d> .\vbpc.exe flash --dry-run a.bin
PS C:\vb6816d> .\vbpc.exe flash a.bin
```

| コマンド | 成功の目印 |
|---|---|
| status | `COMn に接続しました` |
| id | `このターゲットの購入時のファームウェア: backup\origin_<BTIF>.bin` |
| read | `0x00000-0x7FFFF を a.bin に保存しました` (約 3 秒)。2 回読んで `Get-FileHash` が同じなら確実 |
| flash --dry-run | `保護セクタで異なる内容 0` |
| flash | `書き込み完了` (違いが無ければ `書き込むものはありません`) |

- 2 回目以降のコマンドは、前のコマンドの 10 秒あとに本製品が起動してから差し直してください
- flash は違うセクタだけを書き、書く前の 512KB を `backup\backup_<BTIF>_<連番>.bin` に残します (前のバックアップと同じ内容なら作らない)。戻すときは、そのファイルを flash します
- 新しい差分ファイルが公開されたら、`.\vbpc.exe patch --dry-run <差分.jlp>` のあと `.\vbpc.exe patch <差分.jlp>` で書けます (`backup\origin_<BTIF>.bin` を使う)
- 書いたファイルで動かなくなっても、モニタは毎回約 3 秒現れるので、先に vbpc を起動しておけば書き戻せます
- コマンドとオプションの一覧は `.\vbpc.exe --help` と [詳しい版の 2.9 節](guide-2-vbpc.md#29-コマンドとオプションの一覧) にあります

### 3.3 購入時の状態に戻す (clone)

第 1 部で作った `origin_<BTIF>.bin` を、Flash の全体に書き込みます。第 1 部と第 2 部で書いた部分も、常駐のモニタも、すべて購入時の中身に戻ります。

```powershell
PS C:\vb6816d> .\vbpc.exe clone --dry-run backup\origin_0123456789abcdef0123.bin
PS C:\vb6816d> .\vbpc.exe clone backup\origin_0123456789abcdef0123.bin
```

| コマンド | 成功の目印 |
|---|---|
| clone --dry-run | `書き込むセクタ 17、うち保護セクタ 4` (数は使い方で違う) |
| clone | `続行するには CLONE と入力して Enter を押してください` で `CLONE` と入力する。`Flash の全体がイメージ (ターゲットの BTIF を入れたもの)と一致しました` で成功 |

- 0123456789abcdef0123 は、そのターゲットの BTIF に置き換えます。**別のターゲットの origin ファイルは書かないでください**
- 途中で本製品を抜いたり、Ctrl+C で止めたりしないでください。失敗したときは `RETRY` と入力してやり直します
- 戻したあとは、追加の音声、COM ポート、キーボードの機能が無くなります (vbpc も使えなくなる)。もう一度改造するときは、第 1 部の check から行います
- vbpc で接続できないとき (モニタが動かないとき) は、Raspberry Pi で `sudo VB_LANG=ja ./vbpi clone backup/origin_<BTIF>.bin` を実行します ([詳しい版の 2.8 節](guide-2-vbpc.md#28-困ったとき))
- 表示の例は [詳しい版の 2.7 節](guide-2-vbpc.md#27-購入時の状態に戻す-clone) にあります
