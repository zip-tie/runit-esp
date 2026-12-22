# sys_tcp

TCP client sockets over lwIP, on the network the board has joined. A socket is held by the module that talks over it and is used by one task, with no lock.

## Logic

- Open: close the socket if it is open, resolve the host (IPv4 only), then connect without blocking and wait up to the caller's timeout. The socket then becomes blocking, with no Nagle delay, keep-alive on and a send timeout, so a stalled peer cannot hold the sender forever.
- Send sends all the bytes or fails. Receive never waits, because its user polls in its own loop and must keep sending.
- Send and receive return an errno rather than an error chain, because the user (the MQTT transport) decides what a failure means. Open returns an error chain explaining why it failed.

## Constraints

- Wi-Fi state is not checked here. A socket whose network is gone simply fails.
- There is no table and no limit. Each user holds as many sockets as it needs.
- There is no router, because nothing of this module is on the wire.
- Sockets are a module of their own beside Wi-Fi, so every user of TCP shares one socket code.
- The connect timeout is the caller's, because each user knows how long it may wait.
- Receive never waits: its user polls in its own loop and must keep sending meanwhile.
- IPv4 only.
