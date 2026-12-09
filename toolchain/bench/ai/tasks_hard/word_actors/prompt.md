Write a Koloq program that counts words with worker actors. It takes two command-line arguments K and N (positive integers) and reads lines from standard input until the end of the input (no line is empty).

Spawn K workers, each an actor (`actor class`). Line number i (from 0) is sent to worker i mod K as a message; a worker counts the words of the lines it receives. A word is a maximal run of ASCII letters, compared without case (`The` and `the` are the same word, written in lower case); everything else separates words. When the input ends, ask every worker for its counts and merge them.

Print:
- one line per worker, in order, `worker I: L lines, W words` (I from 1; W counts every occurrence);
- then the N most frequent words, one per line, `WORD COUNT`, by decreasing count and, for equal counts, in alphabetical order; fewer lines when there are fewer than N distinct words.
