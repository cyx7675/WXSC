/* Appended to the actual packet definitions and firmware functions by protocol.py. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static void check(int ok, const char *label)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", label);
        exit(1);
    }
}
#define CHECK(x) check((x), #x)
#define LAYOUT(T, N) CHECK(sizeof(T)==N && offsetof(T, timestamp)==4 && \
    offsetof(T, crc16)==N-4 && offsetof(T, tail)==N-2)

int main(void)
{
    const uint16_t sample[10] = {291,2748,0,4095,1,2,3,4,5,6};
    const uint8_t expected[15] = {0x12,0x3a,0xbc,0,0x0f,0xff,0,0x10,2,0,0x30,4,0,0x50,6};
    uint8_t buf[17] = {0};
    uint16_t input[10];
    int n, i;
    LAYOUT(tx_adc_packet_t, 27);
    LAYOUT(tx_nav_packet_t, 22);
    LAYOUT(tx_motor_packet_t, 23);
    CHECK(offsetof(tx_adc_packet_t, adc_packed)==8);
    CHECK(offsetof(tx_nav_packet_t, lat_accel)==14);
    CHECK(offsetof(tx_motor_packet_t, speed)==17);
    puts("PASS packet layouts");
    CHECK(crc16_modbus((const uint8_t*)"123456789",9)==0x4b37);
    CHECK(crc16_modbus(expected,0)==0xffff);
    puts("PASS CRC-16/MODBUS");
    buf[0]=0x5a;
    buf[16]=0xa5;
    pack_adc12(sample,buf+1);
    CHECK(memcmp(buf+1,expected,15)==0);
    for (n=0;n<4096;n++) {
        for (i=0;i<10;i++) input[i]=(uint16_t)((n+331*i)&4095);
        pack_adc12(input,buf+1);
        CHECK(buf[0]==0x5a && buf[16]==0xa5);
        for (i=0;i<10;i+=2) {
            const uint8_t *p=buf+1+(i/2)*3;
            CHECK(((p[0]<<4)|(p[1]>>4))==input[i]);
            CHECK((((p[1]&15)<<8)|p[2])==input[i+1]);
        }
    }
    puts("PASS ADC reference vector, 4096 values per channel, boundary guards");
    return 0;
}
