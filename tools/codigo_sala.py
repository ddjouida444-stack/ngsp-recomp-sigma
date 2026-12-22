"""Código de sala (igual ao de runtime/vitart/hle_np.cpp) para o IP local desta máquina: python tools/codigo_sala.py <porta> <token>"""
import socket, sys
B32 = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.connect(("8.8.8.8", 53)); ip = s.getsockname()[0]; s.close()
port, tok = int(sys.argv[1]), int(sys.argv[2])
b = socket.inet_aton(ip) + bytes([port >> 8, port & 255, tok >> 8, tok & 255])
v = int.from_bytes(b, "big")
c = B32[(v >> 60) & 0xF] + "".join(B32[(v >> (5 * i)) & 31] for i in range(11, -1, -1))
print(c[:4] + "-" + c[4:8] + "-" + c[8:])
