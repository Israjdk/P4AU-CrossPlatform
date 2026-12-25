// Bridge from the HLE IPC services (svc_ssl.cpp) to the nn::socket descriptor table in hle_net.cpp.
#pragma once

namespace nx {

// Host fd for a guest descriptor handed out by nn::socket::Socket (or -1 if it is not one of ours).
int net_guest_socket_host_fd(int guest_fd);

}  // namespace nx
