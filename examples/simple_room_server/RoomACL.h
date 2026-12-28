#pragma once

#include <helpers/ClientACL.h>

// Room server access rules, kept apart from MyMesh so they can be tested on the host.

// Adds or updates the entry for a password login. Returns NULL if there is no room for it, or on a replay.
// Only admin password logins and setperm grants are kept in flash and shown in the access list.
inline ClientInfo* roomPasswordLogin(ClientACL& acl, const mesh::Identity& sender, uint8_t role, uint32_t sender_timestamp) {
  bool shared_pw = role != PERM_ACL_ADMIN;
  ClientInfo* client = acl.putClient(sender, 0, shared_pw);
  if (client == NULL || sender_timestamp <= client->last_timestamp) return NULL;

  client->last_timestamp = sender_timestamp;
  if (!shared_pw || client->permissions == 0 || client->shared_login) {  // shared passwords don't change saved entries
    client->permissions &= ~PERM_ACL_ROLE_MASK;
    client->permissions |= role;
    client->shared_login = shared_pw;
  }
  return client;
}

inline void saveRoomACL(ClientACL& acl, FILESYSTEM* fs) {
  acl.save(fs);   // skips shared password logins
}

// Longest access list reply that can reach the client, for a request with this many flood path bytes.
inline int maxAccessListReply(int flood_path_bytes) {
  // 160: a longer reply is padded past what a companion can pass on to its app (MAX_FRAME_SIZE)
  // a flood reply also carries the request path back, see Mesh::createPathReturn()
  int path_limit = MAX_PACKET_PAYLOAD - 2 - CIPHER_BLOCK_SIZE - 5 - flood_path_bytes;
  return path_limit < 160 ? path_limit : 160;
}

// Appends {6-byte pub_key prefix, permissions} entries at dest[ofs], returns the new length.
// Admins go first, so they are still listed if not everyone fits.
inline int writeRoomAccessList(ClientACL& acl, uint8_t* dest, int ofs, int max_len) {
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < acl.getNumClients() && ofs + 7 <= max_len; i++) {
      auto c = acl.getClientByIdx(i);
      if (c->permissions == 0 || c->shared_login || c->isAdmin() != (pass == 0)) continue;
      memcpy(&dest[ofs], c->id.pub_key, 6); ofs += 6;  // just 6-byte pub_key prefix
      dest[ofs++] = c->permissions;
    }
  }
  return ofs;
}
