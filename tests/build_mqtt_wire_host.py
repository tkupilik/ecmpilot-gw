"""Compile the pinned SDK packet encoder, without copying it into the repository."""
from pathlib import Path
import subprocess

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build-host-tests/mqtt-wire';OUT.mkdir(exist_ok=True)
SDK=Path('C:/Espressif/frameworks/esp-idf-v5.3.2/components/mqtt/esp-mqtt')
clang=sorted(Path('C:/Espressif/tools/esp-clang').glob('*/esp-clang/bin/clang.exe'))[-1]

def run(args):
    result=subprocess.run([str(a) for a in args],cwd=ROOT,capture_output=True,text=True)
    if result.returncode:raise RuntimeError(result.stdout+result.stderr)

# mqtt_msg.h needs only this public enum/type, not the networking/event APIs.
(OUT/'mqtt_client.h').write_text('''#pragma once
#include "esp_err.h"
typedef struct { const char *filter; int qos; } esp_mqtt_topic_t;
typedef enum { MQTT_PROTOCOL_UNDEFINED=0, MQTT_PROTOCOL_V_3_1=1,
               MQTT_PROTOCOL_V_3_1_1=2, MQTT_PROTOCOL_V_5=3 } esp_mqtt_protocol_ver_t;
''')
(OUT/'prefix.h').write_text('''#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
int platform_random(int max);
''')
flags=['--target=x86_64-pc-windows-msvc','-std=c11','-ffreestanding','-fno-builtin',
       '-fno-stack-protector','-O2','-I'+str(OUT),'-Itests/host/include','-Imain',
       '-I'+str(SDK/'lib/include'),'-include',str(OUT/'prefix.h')]
objects=[]
for source in [SDK/'lib/mqtt_msg.c',ROOT/'tests/host/mqtt_wire_fixture.c',ROOT/'main/mqtt_fixed_outbox.c']:
    obj=OUT/(source.name+'.obj');run([clang,*flags,'-c',source,'-o',obj]);objects.append(obj)
run([clang.parent/'lld-link.exe','/dll','/noentry','/nodefaultlib','/machine:x64',
     '/export:mqtt_wire_backpressure',f'/out:{OUT}/mqtt-wire-test.dll',*objects,
     ROOT/'build-host-tests/msvcrt.lib'])
print('Built actual ESP-MQTT wire encoder and fixed-outbox regression fixture')
