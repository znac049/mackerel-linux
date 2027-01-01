/* Dropbear's settings for the SBC-3 */

/* Faster, for more code */
#define DROPBEAR_SMALL_CODE 0

/* Some of the key exchanges and signatures that there's no need for */
#define DROPBEAR_ECDSA 0
#define DROPBEAR_ECDH 0
#define DROPBEAR_DH_GROUP14_SHA1 0

/*
 * Logging in from here with this takes over a minute, making a key for it.
 * OpenSSH 9.9 and later have the quicker mlkem768 (also proof against quantum
 * computers), and older ones curve25519.
 */
#define DROPBEAR_SNTRUP761 0

#define DROPBEAR_X11FWD 0
#define DROPBEAR_SFTPSERVER 1
