# DNS Inspection & Resolver Utility (`net.dns`)

A comprehensive demonstration of RFC-1035 Domain Name System (DNS) querying, record structure modeling, and typed resolution in Koloq, implemented as a CLI-style inspection tool similar to `dig`. Its live queries ask the public resolver 1.1.1.1 about `google.com`: they need the Internet, and their answers change from run to run.

## Features Covered

1. **Supported Record Types**: `net.dns.RecordType` (`A`, `AAAA`, `CNAME`, `MX`, `TXT`, `NS`, `SRV`, `PTR`, `SOA`).
2. **Specialized DNS Structs**:
   - `struct net.dns.MxRecord`: Priority preference and mail exchanger hostname.
   - `struct net.dns.SrvRecord`: Service priority, load-balancing weight, port, and target domain.
3. **Live DNS Queries**:
   - Direct IPv4 address resolution (`resolve_a`).
   - IPv6 address resolution (`resolve_aaaa`).
   - Mail exchanger resolution (`resolve_mx`).
   - Text, SPF, and domain ownership verification resolution (`resolve_txt`).
4. **Metadata & TTL Inspection**: Accessing record owner names, time-to-live (`ttl()`), and formatted values via `net.dns.DnsRecord`.
5. **Type Safety & Error Handling**:
   - Guarding against invalid typed record casts (calling `as_mx()` on an `A` record raises `net.dns.DnsException`).
   - Resilient handling of non-existent domains and network timeouts.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_dns_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

