"""Production mDNS advertiser API contract and failure cleanup; no radio/CAN."""
import ctypes
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]


class DiscoveryTests(unittest.TestCase):
    def test_advertiser_identity_hostname_updates_and_failure_cleanup(self):
        out = ROOT / 'build-host-discovery'
        out.mkdir(exist_ok=True)
        (out / 'esp_mac.h').write_text('''#pragma once
#include <stdint.h>
#include "esp_err.h"
enum { ESP_MAC_WIFI_STA = 0 };
esp_err_t esp_read_mac(uint8_t *, int);
''')
        (out / 'mdns.h').write_text('''#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct { const char *key, *value; } mdns_txt_item_t;
esp_err_t mdns_init(void);
void mdns_free(void);
esp_err_t mdns_hostname_set(const char *);
esp_err_t mdns_service_add(const char *, const char *, const char *, uint16_t, mdns_txt_item_t *, size_t);
''')
        (out / 'fixture.c').write_text('''
#include "discovery.h"
#include "gateway.h"
#include "mdns.h"
#include <string.h>
static int fail_at, initialized, freed, hostname_calls, service_calls;
static const char *hostname = "ecmpilot-gw";
static char observed_hostname[33];
static int service_ok;
int esp_read_mac(uint8_t *mac, int which) {
    const uint8_t value[6] = {0x30,0xed,0xa0,0xac,0x23,0x28};
    (void)which; memcpy(mac,value,6); return fail_at==1 ? ESP_FAIL : ESP_OK;
}
void gw_hostname_get(char *out) { strcpy(out,hostname); }
esp_err_t mdns_init(void) { ++initialized; return fail_at==2 ? ESP_FAIL : ESP_OK; }
void mdns_free(void) { ++freed; }
esp_err_t mdns_hostname_set(const char *value) {
    ++hostname_calls; strcpy(observed_hostname,value); return fail_at==3 ? ESP_FAIL : ESP_OK;
}
esp_err_t mdns_service_add(const char *name,const char *type,const char *proto,uint16_t port,mdns_txt_item_t *txt,size_t n) {
    ++service_calls;
    service_ok = !strcmp(name,"eCMPilot-AC2328") && !strcmp(type,"_ecmpilot") && !strcmp(proto,"_udp") && port==42840 && n==2 &&
        !strcmp(txt[0].key,"id") && !strcmp(txt[0].value,"ecmpilot-30eda0ac2328") && !strcmp(txt[1].key,"proto") && !strcmp(txt[1].value,"0");
    return fail_at==4 ? ESP_FAIL : ESP_OK;
}
#define CHECK(x) do { if (!(x)) return __LINE__; } while(0)
int test_all(void) {
    CHECK(gw_discovery_update_hostname()==ESP_OK && hostname_calls==0);
    for (fail_at=1; fail_at<=4; ++fail_at) {
        initialized=freed=hostname_calls=service_calls=0;
        CHECK(gw_discovery_start()==ESP_FAIL);
        CHECK(initialized==(fail_at==1 ? 0 : 1));
        CHECK(freed==(fail_at>=3 ? 1 : 0));
        int before=hostname_calls;
        CHECK(gw_discovery_update_hostname()==ESP_OK && hostname_calls==before);
    }
    fail_at=0; initialized=freed=hostname_calls=service_calls=0;
    CHECK(gw_discovery_start()==ESP_OK);
    CHECK(service_ok && initialized==1 && freed==0 && hostname_calls==1 && service_calls==1);
    CHECK(!strcmp(observed_hostname,"ecmpilot-gw"));
    hostname="car-work";
    CHECK(gw_discovery_update_hostname()==ESP_OK && hostname_calls==2 && !strcmp(observed_hostname,"car-work"));
    CHECK(gw_discovery_start()==ESP_ERR_INVALID_STATE && initialized==1 && service_calls==1);
    return 0;
}
''')
        clang = sorted(Path('C:/Espressif/tools/esp-clang').glob('*/esp-clang/bin/clang.exe'))[-1]
        flags = ['--target=x86_64-pc-windows-msvc', '-std=c11', '-ffreestanding', '-fno-builtin',
                 '-fno-stack-protector', '-O2', '-Wall', '-Wextra', '-Werror', f'-I{out}', '-Itests/host/include', '-Imain']
        objects = []
        for source in [out / 'fixture.c', ROOT / 'main/discovery.c', ROOT / 'tests/host/clock.c']:
            obj = out / (source.name + '.obj')
            subprocess.run([str(clang), *flags, '-c', str(source), '-o', str(obj)], cwd=ROOT, check=True)
            objects.append(str(obj))
        subprocess.run([str(clang.parent / 'llvm-dlltool.exe'), '-m', 'i386:x86-64', '-d', 'tests/host/msvcrt.def', '-l', str(out / 'msvcrt.lib')], cwd=ROOT, check=True)
        subprocess.run([str(clang.parent / 'lld-link.exe'), '/dll', '/noentry', '/nodefaultlib', '/machine:x64', '/export:test_all', f'/out:{out}/discovery.dll', *objects, str(out / 'msvcrt.lib')], cwd=ROOT, check=True)
        self.assertEqual(0, ctypes.CDLL(str(out / 'discovery.dll')).test_all(), 'C fixture assertion line')
