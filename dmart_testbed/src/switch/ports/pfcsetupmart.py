# Port bring-up for the Tofino, run once per boot before the control plane.
# A PTF test: it adds every front-panel port listed below at 50 Gbps (no FEC,
# auto-negotiation on) and enables it. From the SDE, in a shell with bf_switchd running:
#   export PYTHONPATH=$SDE_INSTALL/lib/python3.5/site-packages/bf-ptf/ptf:$PYTHONPATH
#   $SDE/run_p4_tests.sh -p dmart_data_plane -t dmart_testbed/src/switch/ports
# (no test parameters: without setup/cleanup flags the ports are set up)
# SITE-SPECIFIC: fp_ports and fp_ports100 are the front-panel ports our hosts and
# the loopback cable are plugged into. Replace them with yours.
import logging
import os
import pd_base_tests
import pal_rpc
import random
import sys
import time
import unittest

from pal_rpc.ttypes import *
from ptf import config
from ptf.testutils import *
from ptf.thriftutils import *
from res_pd_rpc.ttypes import *
from ptf import config
from ptf.thriftutils import *

from res_pd_rpc.ttypes import *
from port_mapping import *

from tm_api_rpc.ttypes import *

this_dir = os.path.dirname(os.path.abspath(__file__))

fp_ports = ["30/0", "29/0","28/0", "26/0", "27/0", "25/0", "24/0", "23/0", "20/0", "19/0", "18/0", "17/0", "16/0", "15/0", "12/0", "37/0", "38/0", "39/0", "40/0", "41/0", "42/0", "43/0", "44/0", "45/0", "46/0", "47/0", "48/0", "52/0", "8/0", "22/0", "53/0"]  # making g and e to 100G
fp_ports100 = ["5/0", "13/0", "7/0", "21/0", "9/0", "49/0", "10/0", "50/0", "11/0", "51/0", "6/0", "14/0"]  # making g and e to 100G
def toInt8(n):
  n = n & 0xff
  return (n ^ 0x80) - 0x80

class pfcTest(pd_base_tests.ThriftInterfaceDataPlane):
    def __init__(self):
        pd_base_tests.ThriftInterfaceDataPlane.__init__(self,
                                                        ["switch"])

    # The setUp() method is used to prepare the test fixture. Typically
    # you would use it to establich connection to the Thrift server.
    #
    # You can also put the initial device configuration there. However,
    # if during this process an error is encountered, it will be considered
    # as a test error (meaning the test is incorrect),
    # rather than a test failure
    def setUp(self):
        # initialize the connection
        pd_base_tests.ThriftInterfaceDataPlane.setUp(self)
        self.sess_hdl = self.conn_mgr.client_init()
        self.dev_tgt = DevTarget_t(0, hex_to_i16(0xFFFF))
        self.devPort50 = []
        self.devPort100 = []
        self.devPorts = []
        self.LPPorts = []
        self.dev = 0
        self.platform_type = "mavericks"
        # get the device ports from front panel ports
        try:
            for fpPort in fp_ports:
                port, chnl = fpPort.split("/")
                devPort = \
                    self.pal.pal_port_front_panel_port_to_dev_port_get(0,
                                                                    int(port),
                                                                    int(chnl))
                self.devPort50.append(devPort)
            for fpPort in fp_ports100:
                port, chnl = fpPort.split("/")
                devPort = \
                    self.pal.pal_port_front_panel_port_to_dev_port_get(0,
                                                                    int(port),
                                                                    int(chnl))
                self.devPort100.append(devPort)

            if test_param_get('setup') == True or (test_param_get('setup') != True
                and test_param_get('cleanup') != True):

                # add and enable the platform ports
                for i in self.devPort50:
                    self.pal.pal_port_add(0, i,
                                        pal_port_speed_t.BF_SPEED_50G,
                                        pal_fec_type_t.BF_FEC_TYP_NONE) #pal_fec_type_t.BF_FEC_TYP_REED_SOLOMON
                    self.pal.pal_port_an_set(0, i, 2);
                    self.pal.pal_port_enable(0, i)
                for i in self.devPort100:
                    self.pal.pal_port_add(0, i,
                                        pal_port_speed_t.BF_SPEED_50G,
                                        pal_fec_type_t.BF_FEC_TYP_NONE) #pal_fec_type_t.BF_FEC_TYP_REED_SOLOMON
                    self.pal.pal_port_an_set(0, i, 2);
                    self.pal.pal_port_enable(0, i)
            self.devPorts = self.devPort50 + self.devPort100

        except Exception as e:
            print("Some Error in port init")
        
        #for i in range(len(self.devPorts)):
            #print("dev port={}".format(self.devPorts[i]))

        #for i in range(len(self.devPorts)):

        #for i in range(len(self.devPorts)):
        print("Done with PFC")

        return 

    def runTest(self):
        print("runTest")
    
    def tearDown(self):
        return 

