/* Opening /dev/framechanN (#2614).  The driver removes the nodes with the sensor and makes them again with the next
 * AddSensor; the hotplug helper (mdev) can handle the old "remove" after the new node is there, so the name is missing for
 * a moment.  Vendor EnableChn tries 257 times, 10 ms apart, whatever the error is: T41 1.2.5 libimp 0x7340c / 0x734c4,
 * T40 1.3.1 0x95a14 / 0x95ac0, T32 2.2.0 0x144d94 / 0x144db0, T33 2.0.2.1 0x13f224 / 0x13f240.
 * Stock CreateChn does not open the node.  Here the open sits in CreateChn; the caller drops its lock while it waits, and it
 * waits only for a node that is on its way: ENOENT, or ENODEV of an old node whose dynamic misc minor is free (#2633). */
#ifndef OPENIMP_FRAMECHAN_OPEN_H
#define OPENIMP_FRAMECHAN_OPEN_H
#define OPENIMP_FRAMECHAN_TRIES     257
#define OPENIMP_FRAMECHAN_WAIT_US   10000
#define OPENIMP_FRAMECHAN_COMING(e) ((e) == ENOENT || (e) == ENODEV)
#endif
