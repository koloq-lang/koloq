# Frozen reference sessions of the DAP conformance

Each `<test file>__<test>__<n>.json` is the `n`-th session a test of `tests/dap` ran with
the reference adapter (the Python one): the requests it sent, the messages it received
(each with the number of requests sent before it arrived), and the adapter's exit code.
The directory the test programs were compiled into is written `<NXDAP_WORK>`
(`<NXDAP_WORK_REAL>` with symbolic links resolved).

`NX_DAP_REFERENCE=replay` serves them instead of running the adapter: `kqvmdbg` is then
compared with a frozen reference, without Python (the gate's N1 and N2). A test whose
requests no longer match its recording fails and says so.

**To record them again** -- after a change to a test of `tests/dap`, or to the behaviour
both adapters agree on -- with the reference adapter still in the tree:

    NX_DAP_REFERENCE=record python3 -m pytest tests/dap

then read the diff of this directory before committing it: a recording that changes
without a reason is a regression, not an update. Once C2 retires the Python adapter,
the recordings are the reference; a deliberate change of the DAP behaviour edits them
in the same commit, and says so.
