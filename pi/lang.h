// lang.h - 表示の言語を選ぶ (vbpi と vbpc で共通、2027/01/02)
//
// 日本語の環境なら日本語、それ以外は英語で表示する。文言は TR("english", "日本語") の形で並べて書く。
// 書式の引数 (%u など) の数と順は、英語と日本語で同じにする (printf に渡す引数は 1 組のため)。
// 打ってもらう語 (CLONE、UNLOCK、RETRY)、命令とオプションの名前、先頭の [INFO] などは訳さない。
//
// 判断 (lang_init):
//   1. 環境変数 VB_LANG が "ja" か "en" で始まれば、それに従う (調べるときに英語に固定するため)
//   2. Windows: 表示の言語 (GetUserDefaultUILanguage) の主言語が日本語 (LANG_JAPANESE) なら日本語。
//      日本語のときは、コンソールの出力の文字コードを UTF-8 (65001) にし、終わるときに元に戻す
//   3. それ以外 (Linux): LC_ALL、LC_MESSAGES、LANG の順で最初に空でないものを見て、"ja" で始まり
//      文字コードが UTF-8 ("UTF-8" か "utf8"、大文字と小文字は問わない) なら日本語

#ifndef LANG_H
#define LANG_H

extern int g_ja;                // 1 = 日本語で表示する

// 起動のときに 1 回呼ぶ
void lang_init(void);

#define TR(en, ja) (g_ja ? (ja) : (en))

#endif
