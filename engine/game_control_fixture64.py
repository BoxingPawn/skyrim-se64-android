#!/usr/bin/env python3
"""Public synthetic XInput v2 shared-memory fixture (44 bytes, no game bytes).

These are the exact literal packet bytes asserted by canonical Core's
test_v2_literal_packet_bytes (integration/game-control-v2/core-v2.patch),
i.e. Core.se64_pack({'buttons':0x1000,'left_trigger':255,'right_trigger':128,
'thumb_lx':-32768,'thumb_ly':32767,'thumb_rx':-1,'thumb_ry':1,
'cursor_x':123,'cursor_y':-456,'mouse_buttons':2}, 0x12345678, 0xabcdef01).
check_game_control_xinput64.c consumes the file written here as argv[1].
"""
import sys

LITERAL = ('49584953020000007856341201efcdab00100000ff800080ff7fffff0100'
           '00007b00000038feffff02000000')

def main():
    data = bytes.fromhex(LITERAL)
    if len(data) != 44:
        raise SystemExit('fixture literal is not the 44-byte v2 packet')
    out = sys.argv[1] if len(sys.argv) > 1 else '/dev/stdout'
    with open(out, 'wb') as handle:
        handle.write(data)

if __name__ == '__main__':
    main()
