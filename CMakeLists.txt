cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(pynq_z1_hello)

target_sources(app PRIVATE src/main.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/pl_test.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_uart.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_i2c.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_spi.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_hwspi.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_lin.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/lab_can.c)
target_sources_ifdef(CONFIG_ZYNQ7000_FPGA app PRIVATE src/hdmibench.c)
target_sources_ifdef(CONFIG_NET_SOCKETS_PACKET app PRIVATE src/l2bench.c)
target_sources_ifdef(CONFIG_ZYNQ7000_XADC app PRIVATE src/xadc_test.c)
target_sources_ifdef(CONFIG_WDT_CDNS app PRIVATE src/wdt_test.c)
target_sources_ifdef(CONFIG_SPI_XLNX_ZYNQ_QSPI app PRIVATE src/qspi_test.c)
target_sources_ifdef(CONFIG_DMA_XLNX_ZYNQ_PL330 app PRIVATE src/dma_test.c)
target_sources_ifdef(CONFIG_SMP app PRIVATE src/zynq7000_smp.c)
if(NOT CONFIG_SMP)
	target_sources(app PRIVATE
		src/cpu1_cmd.c
		src/cpu1_trampoline.S
	)
endif()
