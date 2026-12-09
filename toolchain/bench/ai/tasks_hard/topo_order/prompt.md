Write a Koloq program that orders tasks under constraints. It reads lines from standard input until the end of the input (no line is empty). Each line is either `A -> B` (task A must come before task B) or a single task name (a task without constraint). Names are made of letters, digits and `_`; spaces may surround `->`.

Print the tasks on one line, separated by single spaces, in an order that respects every constraint; when several tasks could come next, take the smallest name in byte order (so the order is unique).

If the constraints have a cycle, print instead `cycle: ` followed by the names of the tasks that can never be placed, in byte order, separated by single spaces. A task listed twice, or a constraint given twice, counts once.
