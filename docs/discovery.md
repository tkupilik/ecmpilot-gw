# Local gateway discovery

The gateway advertises `_ecmpilot._udp.local.` through Espressif mDNS1.14.0.
The service port is42840. TXT `id` is the same `ecmpilot-<STA MAC>` identity
used in UDP replies; TXT `proto=0` identifies the supported protocol. The
instance name is `eCMPilot-<last three MAC bytes>`. The configured hostname
also becomes `<hostname>.local` for clients with an mDNS-capable resolver.
No router DNS record or central discovery server is required.

The responder serves both default Wi-Fi STA and setup-AP interfaces. The
component handles interface address, connect/disconnect and AP start/stop
events. A hostname edit updates the responder without changing gateway ID.
Discovery starts after the UDP listener. An mDNS startup failure is logged and
does not disable web, UDP, GVRET or CAN. The responder does not request vehicle
wake-up or send CAN frames.

The Android app defaults to automatic discovery on its selected physical Wi-Fi
or Ethernet network. It scans for at most3 seconds, resolves matching services,
then stops discovery and releases its temporary multicast lock. A saved gateway
is selected by ID, so its IP can change between home, work and direct AP use.
For initial setup, more than one distinct ID requires manual selection through
the configured address; the app does not pick a random gateway.

Before adopting an advertised endpoint, the app sends only `info.get` and
checks the actual reply against the advertised ID. The usual saved-ID check
still applies. This is consistency checking, not cryptographic authentication.
No vehicle action is sent as a probe or replayed because an endpoint changed.
If discovery is unavailable or the advertised endpoint does not answer, the app
tries its configured hostname/IP and port. Automatic discovery can be disabled
in Connection settings for manual-only operation. Diagnostics records the path;
Gateway settings displays the actual connected IP.

For direct AP use, enable the optional setup AP on the GW, connect the phone
to `eCMPilot-XXXXXX` and keep that Wi-Fi connection without internet. DHCP gives
the phone a `192.168.4.x` address; the gateway is `192.168.4.1`. Discovery uses
that Wi-Fi even when it is not Android's internet route. The existing VPN
binding fallback remains subject to the VPN's local-network routing policy.
The app does not automatically join Wi-Fi networks. This change does not add
a UDP53 DNS server or a captive portal.

**Turn off setup AP when connected to Wi-Fi** is enabled by default and saved
independently of the fallback enable switch. Once the GW gets an IP address
on a known Wi-Fi network, it turns off the AP (within the next one-second
network tick), disconnecting any phones using it. After Wi-Fi is lost, AP
fallback returns after 30 seconds if enabled. Scanning for known networks
continues while the AP is running. Uncheck this option to keep an already
active AP running alongside a successful Wi-Fi connection. The option does
not turn the AP on while already connected; fallback still requires an outage.

The GW web page's **Wi-Fi setup → Connect your phone** section shows a Wi-Fi
QR code with the saved AP name and password. Scan it with the phone camera
to join the setup network, then open the app. Enable AP fallback and save
first if it is disabled. The code is generated locally without internet or
an external service. Editing the password hides the old code until the new
password is successfully saved; saving a blank password keeps the existing one.

mDNS requires multicast reachability on the local segment. A corporate/guest
network may block multicast or isolate clients; manual IP only helps the former.
Direct GW AP is the alternative when the shared network isolates clients.

## Verification

Offline checks cover the production advertiser's identity/port/TXT registration,
hostname updates and cleanup on MAC, init, hostname and service-add failures.
Android JVM checks cover LAN/AP addresses, saved-ID selection after IP changes,
ambiguous discovery, read-only identity verification, wrong replies, timeout
fallback and cancellation/socket cleanup. Builds include the real Espressif
component and Android NSD calls. These checks do not replace a phone/GW radio
test of STA-to-AP roaming, VPN behavior or multicast filtering on a particular LAN.

The existing opt-in `LocalConnectionDeviceTest` can exercise discovery by querying
`info.get` and `state.get` without vehicle actions. Repeat on home Wi-Fi and on
the GW AP, including with mobile data enabled, and verify the discovery path in
diagnostics. Disable automatic discovery to verify the manual address fallback.

On 2026-11-07, the real Samsung SM-A556B (Android API36) passed
`LocalConnectionDeviceTest` on the home LAN using `mdns-only.invalid` as its
fallback host. The phone found the actual GW through mDNS and successfully
queried `info.get` and `state.get`, so router DNS/manual-host fallback could
not account for the success. The app update preserved its existing settings
and gateway identity. No vehicle actions were requested. Direct AP and roaming
between STA/AP remain to be checked on the radio hardware.
