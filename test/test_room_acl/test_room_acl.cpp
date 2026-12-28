#include <gtest/gtest.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// in-memory stand-in for the ESP32 flavour of fs::FS / File
struct File {
  std::vector<uint8_t>* data = nullptr;
  size_t pos = 0;
  explicit operator bool() const { return data != nullptr; }
  size_t read(uint8_t* dest, size_t len) {
    size_t n = std::min(len, data->size() - pos);
    memcpy(dest, data->data() + pos, n);
    pos += n;
    return n;
  }
  size_t write(const uint8_t* src, size_t len) {
    data->insert(data->end(), src, src + len);
    return len;
  }
  void close() {}
};

struct MockFS {
  std::map<std::string, std::vector<uint8_t>> files;
  bool mkdir(const char*) { return true; }
  bool exists(const char* name) { return files.count(name) > 0; }
  void remove(const char* name) { files.erase(name); }
  File open(const char* name) { return File{&files[name]}; }
  File open(const char* name, const char*, bool) {
    files[name].clear();
    return File{&files[name]};
  }
};

#define FILESYSTEM MockFS
#include "helpers/ClientACL.cpp"
#include "../../examples/simple_room_server/RoomACL.h"

namespace mesh {
Identity::Identity() { memset(pub_key, 0, sizeof(pub_key)); }
LocalIdentity::LocalIdentity() : Identity() { memset(prv_key, 0, sizeof(prv_key)); }
void LocalIdentity::calcSharedSecret(uint8_t* secret, const uint8_t*) const { memset(secret, 0x11, PUB_KEY_SIZE); }
}

static mesh::Identity user(uint8_t n) {
  mesh::Identity id;
  memset(id.pub_key, n, PUB_KEY_SIZE);
  return id;
}

struct RoomACLTest : ::testing::Test {
  MockFS fs;
  mesh::LocalIdentity self_id;
  ClientACL acl;
  uint32_t now = 1000;

  ClientInfo* login(uint8_t n, uint8_t role) { return roomPasswordLogin(acl, user(n), role, now++); }
  bool setperm(uint8_t n, uint8_t perms) {
    return acl.applyPermissions(self_id, user(n).pub_key, PUB_KEY_SIZE, perms);
  }
  void reboot() {
    saveRoomACL(acl, &fs);
    acl = ClientACL();
    acl.load(&fs, self_id);
  }
  // first pub_key byte of each listed entry -> permissions
  std::map<int, int> list(int max_len = 160) {
    uint8_t buf[MAX_PACKET_PAYLOAD];
    int len = writeRoomAccessList(acl, buf, 4, max_len);
    std::map<int, int> entries;
    for (int ofs = 4; ofs < len; ofs += 7) entries[buf[ofs]] = buf[ofs + 6];
    return entries;
  }
  int role(uint8_t n) {
    ClientInfo* c = acl.getClient(user(n).pub_key, PUB_KEY_SIZE);
    return c ? c->permissions : -1;
  }
};

using Entries = std::map<int, int>;

TEST_F(RoomACLTest, SetpermUsersAreListedAndSurviveReboot) {
  ASSERT_TRUE(setperm(1, PERM_ACL_READ_ONLY));
  ASSERT_TRUE(setperm(2, PERM_ACL_READ_WRITE));
  ASSERT_TRUE(setperm(3, PERM_ACL_ADMIN));
  Entries expected = {{1, PERM_ACL_READ_ONLY}, {2, PERM_ACL_READ_WRITE}, {3, PERM_ACL_ADMIN}};
  EXPECT_EQ(list(), expected);
  reboot();
  EXPECT_EQ(list(), expected);
}

TEST_F(RoomACLTest, SharedPasswordLoginsAreNotStoredOrListed) {
  ASSERT_NE(login(1, PERM_ACL_READ_WRITE), nullptr);
  ASSERT_NE(login(2, PERM_ACL_GUEST), nullptr);
  ASSERT_NE(login(3, PERM_ACL_ADMIN), nullptr);
  EXPECT_EQ(list(), (Entries{{3, PERM_ACL_ADMIN}}));
  reboot();
  EXPECT_EQ(role(1), -1);
  EXPECT_EQ(role(2), -1);
  EXPECT_EQ(role(3), PERM_ACL_ADMIN);
}

TEST_F(RoomACLTest, GrantAfterPasswordLoginIsKept) {
  login(1, PERM_ACL_READ_WRITE);
  setperm(1, PERM_ACL_READ_ONLY);
  reboot();
  EXPECT_EQ(list(), (Entries{{1, PERM_ACL_READ_ONLY}}));
}

TEST_F(RoomACLTest, PasswordLoginDoesNotChangeGrantedRole) {
  setperm(1, PERM_ACL_READ_ONLY);
  setperm(2, PERM_ACL_READ_WRITE);
  setperm(3, PERM_ACL_ADMIN);
  login(1, PERM_ACL_READ_WRITE);
  login(2, PERM_ACL_GUEST);
  login(3, PERM_ACL_READ_WRITE);
  reboot();
  EXPECT_EQ(list(), (Entries{{1, PERM_ACL_READ_ONLY}, {2, PERM_ACL_READ_WRITE}, {3, PERM_ACL_ADMIN}}));
}

TEST_F(RoomACLTest, AdminPasswordLoginRaisesAndSaves) {
  setperm(1, PERM_ACL_READ_ONLY);
  login(1, PERM_ACL_ADMIN);
  login(2, PERM_ACL_READ_WRITE);
  login(2, PERM_ACL_ADMIN);
  reboot();
  EXPECT_EQ(list(), (Entries{{1, PERM_ACL_ADMIN}, {2, PERM_ACL_ADMIN}}));
}

TEST_F(RoomACLTest, SharedPasswordRoleFollowsLatestLogin) {
  login(1, PERM_ACL_GUEST);
  login(1, PERM_ACL_READ_WRITE);
  EXPECT_EQ(role(1), PERM_ACL_READ_WRITE);
  login(1, PERM_ACL_GUEST);
  EXPECT_EQ(role(1), PERM_ACL_GUEST);
}

TEST_F(RoomACLTest, SetpermZeroRemovesAcrossReboot) {
  setperm(1, PERM_ACL_READ_WRITE);
  setperm(2, PERM_ACL_ADMIN);
  reboot();
  ASSERT_TRUE(setperm(1, PERM_ACL_GUEST));
  reboot();
  EXPECT_EQ(list(), (Entries{{2, PERM_ACL_ADMIN}}));
  EXPECT_EQ(role(1), -1);
}

TEST_F(RoomACLTest, ReplayedLoginIsRefused) {
  ASSERT_NE(roomPasswordLogin(acl, user(1), PERM_ACL_READ_WRITE, 500), nullptr);
  EXPECT_EQ(roomPasswordLogin(acl, user(1), PERM_ACL_ADMIN, 500), nullptr);
  EXPECT_EQ(role(1), PERM_ACL_READ_WRITE);
}

TEST_F(RoomACLTest, PasswordLoginsDoNotEvictGrantedUsers) {
  for (int n = 1; n <= MAX_CLIENTS; n++) ASSERT_TRUE(setperm(n, PERM_ACL_READ_WRITE));
  EXPECT_EQ(login(100, PERM_ACL_READ_WRITE), nullptr);
  EXPECT_EQ(role(1), PERM_ACL_READ_WRITE);
  ASSERT_TRUE(setperm(1, PERM_ACL_GUEST));
  EXPECT_NE(login(100, PERM_ACL_READ_WRITE), nullptr);
  EXPECT_NE(login(101, PERM_ACL_READ_WRITE), nullptr);   // takes the other password user's slot
  EXPECT_EQ(role(100), -1);
  EXPECT_EQ(role(2), PERM_ACL_READ_WRITE);
}

TEST_F(RoomACLTest, FileWithOnlyAdminsStillLoads) {
  setperm(1, PERM_ACL_ADMIN);
  acl.save(&fs, [](ClientInfo* c) { return c->isAdmin(); });   // what older firmware wrote
  acl = ClientACL();
  acl.load(&fs, self_id);
  EXPECT_EQ(list(), (Entries{{1, PERM_ACL_ADMIN}}));
}

TEST_F(RoomACLTest, ListIsCutToWholeEntriesWithAdminsFirst) {
  for (int n = 1; n < MAX_CLIENTS; n++) setperm(n, PERM_ACL_READ_WRITE);
  setperm(MAX_CLIENTS, PERM_ACL_ADMIN);
  uint8_t buf[MAX_PACKET_PAYLOAD];
  int len = writeRoomAccessList(acl, buf, 4, maxAccessListReply(0));
  EXPECT_EQ(len, 4 + 22 * 7);
  EXPECT_EQ(buf[4], MAX_CLIENTS);
}

TEST_F(RoomACLTest, ListLimitKeepsReplyDeliverable) {
  EXPECT_EQ(maxAccessListReply(0), 160);    // padded length + 2 must fit a 176 byte companion frame
  EXPECT_EQ(maxAccessListReply(1), 160);
  EXPECT_EQ(maxAccessListReply(10), 151);   // flood reply also carries the request path
  EXPECT_EQ(maxAccessListReply(63), 98);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
