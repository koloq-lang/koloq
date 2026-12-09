# Transactional MIME Mail & SMTP Submission (`net.mail` & `net.smtp`)

A comprehensive demonstration of RFC-5322 email composition, multipart MIME formatting (alternative bodies, file attachments), inbound email parsing, and SMTP client submission in Koloq.

## Features Covered

1. **Email Address Parsers (`net.mail`)**:
   - Parsing single named mailbox strings (`"Name <email>"`) and bare emails (`parse_address`).
   - Parsing comma-separated recipient lists (`parse_address_list`) into arrays of `struct net.mail.Address`.
2. **Multipart Message Composition (`net.mail.Mail`)**:
   - Setting envelope headers: From, To, Cc, Subject.
   - Adding plain text and HTML alternative bodies.
   - Attaching binary and text files (`add_attachment`) with custom MIME types (`text/csv`).
3. **MIME Wire Rendering**:
   - Serializing the message into RFC-2046 MIME byte streams (`render()`).
   - Verifying automatic boundary delimiter generation and `MIME-Version: 1.0`.
4. **Inbound Email Ingestion (`net.mail.ParsedMail`)**:
   - Parsing raw wire bytes back into structured representations (`ParsedMail.parse()`).
   - Extracting sender metadata, plain text, HTML body, and inspecting attachment collections.
5. **SMTP Delivery & Security Profiles (`net.smtp`)**:
   - The security transport levels of `net.smtp.SmtpSecurity` (`NONE`, `STARTTLS`, `TLS`).
   - Sending goes through `net.smtp.SmtpClient` (`ehlo`, `send_mail`, `quit`), which needs a
     server: the demo does not send.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_mail_smtp_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

