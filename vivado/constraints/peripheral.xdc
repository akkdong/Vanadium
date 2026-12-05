#
# UART
#

set_property -dict {PACKAGE_PIN H16 IOSTANDARD LVCMOS33} [get_ports uart_mon_rxd]
set_property -dict {PACKAGE_PIN H17 IOSTANDARD LVCMOS33} [get_ports uart_mon_txd]


#
# LED
#

set_property -dict {PACKAGE_PIN E19 IOSTANDARD LVCMOS33} [get_ports {led_extend_tri_o[0]}]
set_property -dict {PACKAGE_PIN K17 IOSTANDARD LVCMOS33} [get_ports {led_extend_tri_o[1]}]
set_property -dict {PACKAGE_PIN H18 IOSTANDARD LVCMOS33} [get_ports {led_extend_tri_o[2]}]


#
# BUTTONs
#

set_property -dict {PACKAGE_PIN T19 IOSTANDARD LVCMOS33} [get_ports {btn_extend_tri_i[0]}]
set_property -dict {PACKAGE_PIN P19 IOSTANDARD LVCMOS33} [get_ports {btn_extend_tri_i[1]}]
set_property -dict {PACKAGE_PIN U20 IOSTANDARD LVCMOS33} [get_ports {btn_extend_tri_i[2]}]
set_property -dict {PACKAGE_PIN U19 IOSTANDARD LVCMOS33} [get_ports {btn_extend_tri_i[3]}]
set_property -dict {PACKAGE_PIN V20 IOSTANDARD LVCMOS33} [get_ports {btn_extend_tri_i[4]}]



#
# ETHERNET
#

set_property -dict {PACKAGE_PIN W16 IOSTANDARD LVCMOS33} [get_ports GMII_ETH_RX_DV]
set_property -dict {PACKAGE_PIN U14 IOSTANDARD LVCMOS33} [get_ports GMII_ETH_RX_CLK]
set_property -dict {PACKAGE_PIN U15 IOSTANDARD LVCMOS33} [get_ports GMII_ETH_TX_CLK]
set_property -dict {PACKAGE_PIN Y17 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_RXD[3]}]
set_property -dict {PACKAGE_PIN V17 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_RXD[2]}]
set_property -dict {PACKAGE_PIN V16 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_RXD[1]}]
set_property -dict {PACKAGE_PIN Y16 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_RXD[0]}]
set_property -dict {PACKAGE_PIN Y19 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_TXD[3]}]
set_property -dict {PACKAGE_PIN V18 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_TXD[2]}]
set_property -dict {PACKAGE_PIN Y18 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_TXD[1]}]
set_property -dict {PACKAGE_PIN W18 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_TXD[0]}]
set_property -dict {PACKAGE_PIN W19 IOSTANDARD LVCMOS33} [get_ports {GMII_ETH_TX_EN[0]}]
set_property -dict {PACKAGE_PIN W15 IOSTANDARD LVCMOS33} [get_ports MDIO_ETH_mdc]
set_property -dict {PACKAGE_PIN Y14 IOSTANDARD LVCMOS33} [get_ports MDIO_ETH_mdio_io]
