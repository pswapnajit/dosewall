#!/usr/bin/env python3
"""Embed a file as a C byte array: embed.py <in> <symbol> > out.h
SPDX-License-Identifier: MIT"""
import sys

data = open(sys.argv[1], "rb").read()
sym = sys.argv[2]
print(f"/* Generated from {sys.argv[1]} by tools/embed.py - do not edit. */")
print(f"static const unsigned char {sym}[] = {{")
for i in range(0, len(data), 16):
    print("  " + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
print("};")
print(f"static const unsigned int {sym}_len = {len(data)};")
