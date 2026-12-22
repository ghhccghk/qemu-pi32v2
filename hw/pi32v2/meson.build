pi32v2_hw_ss = ss.source_set()
pi32v2_hw_ss.add(when: 'CONFIG_PI32V2_TEST',
                 if_true: files('test-machine.c', 'wl83-elf.c', 'wl83-dcp.c',
                                'wl83-crc.c', 'wl83-p33.c', 'wl83-clock.c',
                                'wl83-core.c', 'wl83-gpio.c', 'wl83-uart.c',
                                'wl83-iic.c', 'wl83-iic-script.c',
                                'wl83-ledc.c', 'wl83-pwm.c',
                                'wl83-spitz.c', 'wl83-spi1.c', 'wl83-spi2.c',
                                'wl83-nor.c', 'wl83-can.c', 'wl83-dma2d.c',
                                'wl83-gpu.c', 'wl83-gpcnt.c', 'wl83-dmm.c',
                                'wl83-cst3240.c'))
hw_arch += {'pi32v2': pi32v2_hw_ss}
