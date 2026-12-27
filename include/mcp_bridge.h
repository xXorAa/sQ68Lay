#pragma once

enum {
  MCP_BRIDGE_OP_KEY = 1,
  MCP_BRIDGE_OP_MEMORY,
  MCP_BRIDGE_OP_SCREENSHOT,
  MCP_BRIDGE_OP_QUIT,
};

enum {
  MCP_BRIDGE_STATUS_OK,
  MCP_BRIDGE_STATUS_INVALID,
  MCP_BRIDGE_STATUS_UNAVAILABLE,
};

void mcp_bridge_open(void);
void mcp_bridge_close(void);
int mcp_bridge_poll(void);
