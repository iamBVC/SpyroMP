/* src/native/host/firewall.h — see firewall.c. */
#ifndef SPYROMP_FIREWALL_H
#define SPYROMP_FIREWALL_H

/* Hosting on Windows: makes sure a firewall rule lets UDP PORT in, asking
   for administrator rights to add it when it is missing. */
void firewall_open_port(int port);

#endif
