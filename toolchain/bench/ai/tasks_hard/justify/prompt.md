Write a Koloq program that justifies text. It takes one command-line argument W (a positive integer, the width) and reads the text from standard input until the end of the input (no line is empty). The words are the maximal runs of characters other than spaces, over all the lines, in order. Widths count characters (Unicode code points), not bytes: `é` and `日` are one character each.

Fill lines greedily: a line takes as many words as fit in W characters with at least one space between words. Then:
- every line but the last is fully justified: spaces are added between its words so that it is exactly W characters wide; when the spaces cannot be shared equally, the leftmost gaps get one more;
- a line holding a single word is left-aligned;
- the last line is left-aligned, words separated by one space;
- a word longer than W stands alone on its line, unbroken.

Print each line between `|` characters, padded with spaces on the right to W characters when it is shorter (a word longer than W is printed whole, with no padding).
