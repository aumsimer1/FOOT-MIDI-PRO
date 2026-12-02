FOOT MIDI PRO Web Installer

GitHub Pages: upload ALL contents of this folder to the repository root, including firmware subfolders. Settings > Pages > Deploy from a branch > main / (root) > Save. Open the HTTPS Pages URL in Chrome or Edge on desktop.

Local test: from this folder run python -m http.server 8000 and open http://localhost:8000. Internet is needed for ESP Web Tools CDN. Do not double-click index.html.

Back up configuration. Disconnect OTG devices, close Arduino Serial Monitor, connect USB UART. Select matching board and COM port. If connection fails, hold BOOT and tap EN, then release BOOT.

Install / Update uses separate images at offsets from supplied flash_args. Erase option is provided by ESP Web Tools; unchecked is intended to preserve NVS if partition layout matches. No guarantee of migration compatibility.

S3 16MB: bootloader 0x0. DEV 4MB: bootloader 0x1000. Both partitions 0x8000, boot_app0 0xe000, app 0x10000.

Binary chip IDs and offsets checked; actual browser flashing and board operation not tested. DEV hardware behavior must be verified before public release.

Update: S3 BETA 12.1 / DEV BETA 3.1. Dual Switch Save Fix. Back up settings before updating.
https://aumsimer1.github.io/FOOT-MIDI-PRO
