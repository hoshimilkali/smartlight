# VB6816D の書き替え (簡略版) 第 2 部: PC の USB で読み書き (vbpc)

[第 1 部](quick-1-firstwrite.md) で初回の書き込みを終えた本製品 (ダイソーの「ボイスコントロールライト」) を、PC の USB から読み書きする手順の要点です。

- 説明と表示の例、困ったときの表は [詳しい版の第 2 部](guide-2-vbpc.md) にあります
- 電源は PC の USB だけから供給します。本製品は Raspberry Pi の線から外しておきます (3.3 節の手順 2 だけは、PC から外して Raspberry Pi につなぐ)

## 3. PC の USB で読み書き (vbpc)

### 3.1 用意するもの

- Windows 11 の PC
- ファイル: GitHub のこのリポジトリの vbpc.exe と fw4.jlp を、PC の C:\vb6816d に置きます
- 第 1 部でコピーした backup.bin を、C:\vb6816d\unit1\backup.bin に置きます

### 3.2 読み書き

本製品を PC に差すと、モニタが**約 3 秒だけ** COM ポートになります。**先に vbpc を起動し、そのあと本製品を差す (差し直す)** 順にします。
差した直後に LED が 1 回点滅すれば、モニタが動いて USB がつながっています。点滅しなければ、USB のつなぎ方を確かめてください。USB 3 の青いポートに直接差すとつながらないことがあります。そのときは延長ケーブルを通すか、黒いポートに差してください。
vbpc がポートを閉じると、10 秒後に本製品は普段どおり起動します。

```powershell
PS C:\vb6816d> mkdir dump
PS C:\vb6816d> Unblock-File .\vbpc.exe
PS C:\vb6816d> .\vbpc.exe status
PS C:\vb6816d> .\vbpc.exe register unit1\backup.bin fw4.jlp
PS C:\vb6816d> .\vbpc.exe read 0 0x80000 dump\unit1_a.bin
PS C:\vb6816d> .\vbpc.exe flash --dry-run dump\unit1_a.bin
PS C:\vb6816d> .\vbpc.exe flash dump\unit1_a.bin
```

| コマンド | 本製品 | 成功の目印 |
|---|---|---|
| status | 起動後に差す | `connected to COMn` |
| register | つながない (個体ごとに一度) | `original firmware registered as dump\orig\<個体識別番号>.bin` |
| read | 起動後に差す | `saved to dump\unit1_a.bin`。2 回読んで `Get-FileHash` が同じなら確実 |
| flash --dry-run | 起動後に差す | `0 protected and different` |
| flash | 起動後に差す | `flash done` (違いが無ければ `nothing to write`) |

- 2 回目以降のコマンドは、前のコマンドの 10 秒あとに本製品が起動してから差し直してください
- flash は違うセクタだけを書き、書く前の中身を dump\vbpc_<時刻>.bin に残します。戻すときは、そのファイルを flash します
- register しておくと、新しい差分のファイルを `.\vbpc.exe patch [--dry-run] fw4.jlp` で書けます
- 書いたファイルで動かなくなっても、モニタは毎回約 3 秒現れるので、先に vbpc を起動しておけば書き戻せます
- 命令とオプションの一覧は `.\vbpc.exe --help` と [詳しい版の 2.9 節](guide-2-vbpc.md#29-命令とオプションの一覧) にあります

### 3.3 購入時の状態に戻す (vbpc の flash と vbpi の restore)

第 1 部の backup.bin を使い、vbpc と vbpi の 2 段階で、第 2 部で書いた部分も含めて購入時の中身に戻します。順序を逆にはできません (手順 2 のあとはモニタが無くなり、vbpc が使えないため)。

**手順 1 (PC の vbpc)**: 守るセクタ (モニタが起動に使うセクタ) の外を、すべて backup.bin の中身に戻します。

```powershell
PS C:\vb6816d> .\vbpc.exe flash --force --dry-run unit1\backup.bin
PS C:\vb6816d> .\vbpc.exe flash --force unit1\backup.bin
```

| コマンド | 本製品 | 成功の目印 |
|---|---|---|
| flash --force --dry-run | 起動後に差す | `4 protected and different` (守るセクタの 4 つは書かない。数は違うことがある) |
| flash --force | 起動後に差す | `flash done` |

- `--force` は、守るセクタが backup.bin と違っても、そこを飛ばして進める指定です。守るセクタは書きません
- vbpc で接続できないとき (モニタが動かないとき) は、手順 1 を飛ばして手順 2 だけを行います。第 2 部で書いた部分は戻りませんが、第 1 部で書いた 17 セクタは戻ります

**手順 2 (Raspberry Pi の vbpi)**: 残りの守るセクタを戻し、モニタを消します。本製品を PC から外し、[第 1 部の 2.1 節](quick-1-firstwrite.md#21-配線) のとおり Raspberry Pi につなぎ、[2.3 節](quick-1-firstwrite.md#23-本製品の電源を入れるタイミング-vbpi-の全コマンドで共通) のとおりスイッチを操作します。

```sh
$ cd ~/vb6816d
$ sudo ./vbpi --backup-dir unit1 --dry-run restore fw4.jlp unit1/backup.bin | tee unit1/restore_dry.log
$ sudo ./vbpi --backup-dir unit1 restore fw4.jlp unit1/backup.bin | tee unit1/restore.log
```

| コマンド | 成功の目印 |
|---|---|
| --dry-run restore | `dry run: N sectors would be restored` (手順 1 のあとなら N は 4 の見込み) |
| restore | `N sectors restored` と `verify: 128 sectors match` |

- 時間は第 1 部の write と同じくらいか、それより短い見込みです (未計測)。やり直しが多いと長くなるので、中断せずに待ってください
- 戻したあとは、追加の音声、COM ポート、キーボードの機能が無くなります (vbpc も使えなくなる)
- 別の個体の backup.bin では、何もせずに止まります。Raspberry Pi の backup.bin が無くなっていたら、PC にコピーしたものを ~/vb6816d/unit1/ に戻してください
- 表示の例は [詳しい版の 2.7 節](guide-2-vbpc.md#27-購入時の状態に戻す-vbpc-の-flash-と-vbpi-の-restore) にあります
