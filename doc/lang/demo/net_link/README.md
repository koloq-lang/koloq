# The links of a node (`net.link`)

Two nodes of one machine, linked the way the runtime of a cluster links them: the program
starts itself twice as a node -- `kqvm --host --node node-a` and `kqvm --host --node node-b` --
node-a listens on a local socket, node-b connects to it twice (the control lane, then the data
lane), and each gives its two sockets to the virtual machine with `net.link.adopt_local`.
The machine makes the handshake of each lane, checks that the node at the other end is the one
expected and that both lanes come from the same user of the system, and holds the link. node-a
then closes it, and both nodes' `Link` actors emit `lost`: "closed by this node" on node-a,
"closed by the peer" on node-b. The program itself is no node: it only starts the two and
waits for them.

## Features Covered

1. `net.link.adopt_local`: two connected local sockets (`Socket.raw()`) given to the machine.
2. The `Link` actor: `peer()`, `is_open()`, `close()`.
3. The `lost` signal, received by a subscriber (`handles net.link.Link.lost`).
4. A node: a process started with `kqvm --host --node NAME`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_link_demo`. The two nodes are `kqvm` processes:
the program starts them with the `kqvm` on the `PATH`.
