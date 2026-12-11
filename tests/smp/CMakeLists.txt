# SPDX-License-Identifier: MIT
# Ztest: fuz's SMP transport on native_sim, with the real mcumgr (run with Twister, see README.md).

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(fuz_test_smp)

target_sources(app PRIVATE src/client.c src/test_smp.c)
