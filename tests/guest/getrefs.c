// mach_port_get_refs reports per-right user references, including zero for a
// valid name that does not hold the queried right.
#include <mach/mach.h>
#include <stdio.h>

static int bad;

static void expect_refs(mach_port_t name, mach_port_right_t right,
                        kern_return_t want_kr, mach_port_urefs_t want_refs) {
  mach_port_urefs_t refs = 0xdeadbeef;
  kern_return_t kr = mach_port_get_refs(mach_task_self(), name, right, &refs);
  if (kr != want_kr || (kr == KERN_SUCCESS && refs != want_refs)) {
    printf("get_refs name %#x right %d: kr %d refs %u, want kr %d refs %u\n",
           name, right, kr, refs, want_kr, want_refs);
    bad = 1;
  }
}

static void expect_type(mach_port_t name, kern_return_t want_kr, mach_port_type_t want_type) {
  mach_port_type_t type = 0;
  kern_return_t kr = mach_port_type(mach_task_self(), name, &type);
  if (kr != want_kr || (kr == KERN_SUCCESS && type != want_type)) {
    printf("port_type name %#x: kr %d type %#x, want kr %d type %#x\n",
           name, kr, type, want_kr, want_type);
    bad = 1;
  }
}

int main(void) {
  mach_port_t port = MACH_PORT_NULL, once = MACH_PORT_NULL, set = MACH_PORT_NULL;
  if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
      mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_PORT_SET, &set) != KERN_SUCCESS)
    return 1;

  expect_refs(port, MACH_PORT_RIGHT_RECEIVE, KERN_SUCCESS, 1);
  expect_refs(port, MACH_PORT_RIGHT_SEND, KERN_SUCCESS, 0);
  expect_refs(set, MACH_PORT_RIGHT_PORT_SET, KERN_SUCCESS, 1);
  expect_refs(set, MACH_PORT_RIGHT_RECEIVE, KERN_SUCCESS, 0);

  if (mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS ||
      mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
    return 1;
  expect_refs(port, MACH_PORT_RIGHT_SEND, KERN_SUCCESS, 2);

  mach_msg_type_name_t type = 0;
  if (mach_port_extract_right(mach_task_self(), port, MACH_MSG_TYPE_MAKE_SEND_ONCE,
                              &once, &type) != KERN_SUCCESS ||
      type != MACH_MSG_TYPE_PORT_SEND_ONCE)
    return 1;
  expect_refs(once, MACH_PORT_RIGHT_SEND_ONCE, KERN_SUCCESS, 1);
  expect_refs(once, MACH_PORT_RIGHT_SEND, KERN_SUCCESS, 0);

  expect_refs(MACH_PORT_NULL, MACH_PORT_RIGHT_SEND, KERN_SUCCESS, 1);
  expect_refs(MACH_PORT_NULL, MACH_PORT_RIGHT_RECEIVE, KERN_INVALID_NAME, 0);
  expect_refs(MACH_PORT_DEAD, MACH_PORT_RIGHT_SEND, KERN_SUCCESS, 1);
  expect_refs(MACH_PORT_DEAD, MACH_PORT_RIGHT_SEND_ONCE, KERN_SUCCESS, 1);
  expect_refs(MACH_PORT_DEAD, MACH_PORT_RIGHT_RECEIVE, KERN_INVALID_NAME, 0);
  expect_refs(port, (mach_port_right_t)99, KERN_INVALID_VALUE, 0);
  expect_type(MACH_PORT_NULL, KERN_INVALID_NAME, 0);
  expect_type(MACH_PORT_DEAD, KERN_SUCCESS, MACH_PORT_TYPE_DEAD_NAME);
  bad |= mach_port_deallocate(mach_task_self(), MACH_PORT_NULL) != KERN_SUCCESS;
  bad |= mach_port_deallocate(mach_task_self(), MACH_PORT_DEAD) != KERN_SUCCESS;
  bad |= mach_port_mod_refs(mach_task_self(), MACH_PORT_NULL, MACH_PORT_RIGHT_SEND, 1) != KERN_SUCCESS;
  bad |= mach_port_mod_refs(mach_task_self(), MACH_PORT_DEAD, MACH_PORT_RIGHT_SEND_ONCE, 1) != KERN_SUCCESS;
  bad |= mach_port_mod_refs(mach_task_self(), MACH_PORT_DEAD, MACH_PORT_RIGHT_RECEIVE, 1) != KERN_INVALID_NAME;
  bad |= mach_port_mod_refs(mach_task_self(), MACH_PORT_NULL, (mach_port_right_t)99, 1) != KERN_INVALID_VALUE;

  if (port != MACH_PORT_NULL) mach_port_destroy(mach_task_self(), port);
  if (once != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), once);
  if (set != MACH_PORT_NULL) mach_port_mod_refs(mach_task_self(), set, MACH_PORT_RIGHT_PORT_SET, -1);

  printf(bad ? "FAILED\n" : "done\n");
  return bad;
}
