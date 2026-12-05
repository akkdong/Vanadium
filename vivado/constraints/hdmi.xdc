#
#
#


#set_property -dict { IOSTANDARD TMDS_33 } [get_ports {tmds  [*]} ];

#set_property PACKAGE_PIN D19 [get_ports {tmds[0]}];  # (D0+)
#set_property PACKAGE_PIN C20 [get_ports {tmds[1]}];  # (D1+)
#set_property PACKAGE_PIN B19 [get_ports {tmds[2]}];  # (D2+)
#set_property PACKAGE_PIN F19 [get_ports {tmds[3]}];  # (CK+)

#set_property PACKAGE_PIN D20 [get_ports {tmdsb[0]}];
#set_property PACKAGE_PIN B20 [get_ports {tmdsb[1]}];
#set_property PACKAGE_PIN A20 [get_ports {tmdsb[2]}];
#set_property PACKAGE_PIN F20 [get_ports {tmdsb[3]}];

set_property -dict { PACKAGE_PIN F19  IOSTANDARD TMDS_33 } [get_ports TMDS_clk_p]
set_property -dict { PACKAGE_PIN D19  IOSTANDARD TMDS_33 } [get_ports {TMDS_data_p[0]}]
set_property -dict { PACKAGE_PIN C20  IOSTANDARD TMDS_33 } [get_ports {TMDS_data_p[1]}]
set_property -dict { PACKAGE_PIN B19  IOSTANDARD TMDS_33 } [get_ports {TMDS_data_p[2]}]
