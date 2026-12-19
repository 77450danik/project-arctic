// SPDX-License-Identifier: LGPL-2.1-or-later
/*
 * Server-side advanced local procedure call management
 *
 * Copyright 2026 Zhiyi Zhang for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 *
 */

#include "ntos.h"  /* ntos: all that the server's headers and the C library gave */

/* Arctic: connections and messages, as WinUI 3's CoreMessaging uses them
 * (G HUB's tray died on the stubs). A client connects to a named connection
 * port: the request waits in the port's queue until the server accepts it,
 * which makes the server's communication port; what a client sends goes to
 * the connection port's queue with the server's context of that connection,
 * what the server sends goes to the client's port. A synchronous request's
 * reply goes to the requester apart, an event telling it. A port is
 * signaled while a message waits in it (a wait completion packet on it). */

static const WCHAR alpc_port_name[] = {'A','L','P','C',' ','P','o','r','t'};

struct type_descr alpc_port_type =
{
    { alpc_port_name, sizeof(alpc_port_name) }, /* name */
    ALPC_PORT_ALL_ACCESS,                       /* valid_access */
    {                                           /* mapping */
         STANDARD_RIGHTS_READ | ALPC_PORT_QUERY_STATE,
         DELETE | ALPC_PORT_QUERY_STATE,
         0,
         ALPC_PORT_ALL_ACCESS
    },
};

enum alpc_port_enum_type
{
    CONNECTION_PORT,
    COMMUNICATION_PORT
};

enum alpc_port_status
{
    UNINITIALIZED,
    CONNECTED,
    REFUSED,
    DISCONNECTED
};

#define LPC_REQUEST             1
#define LPC_REPLY               2
#define LPC_DATAGRAM            3
#define LPC_PORT_CLOSED         5
#define LPC_CONNECTION_REQUEST  10
#define ALPC_CONNECTION_REPLY   0x7fff  /* ours: a connection accepted or refused, to its client */

#define ALPC_FLAG_REPLY         0x00010000  /* ALPC_MSGFLG_REPLY_MESSAGE */
#define ALPC_FLAG_SYNC          0x00020000  /* ALPC_MSGFLG_SYNC_REQUEST */

struct alpc_port;

struct alpc_message
{
    struct list         entry;          /* in a port's queue, or its replies */
    unsigned int        id;
    unsigned int        type;
    unsigned int        callback_id;
    unsigned int        status;         /* a connection reply's */
    process_id_t        pid;
    thread_id_t         tid;
    client_ptr_t        context;        /* the connection's context, on the server's side */
    data_size_t         size;
    char                data[1];
};

/* a request waiting for its reply, or a connection for its acceptance */
struct alpc_pending
{
    struct list         entry;
    unsigned int        id;
    struct alpc_port   *port;           /* the requester's port (the client's, for a connection) */
    struct object      *event;          /* a synchronous request's, signaled by the reply */
};

struct alpc_port
{
    struct object            obj;                   /* object header */
    enum alpc_port_enum_type type;                  /* communication port or connection port */
    enum alpc_port_status    status;                /* port status */
    struct thread           *thread;                /* thread owning the port */
    unsigned int             flags;                 /* flags in port attributes */
    mem_size_t               max_msg_len;           /* max message length in port attributes */
    struct object           *sync;                  /* signaled while a message waits */
    struct list              queue;                 /* messages to receive */
    struct list              replies;               /* replies to synchronous requests */
    struct alpc_port        *peer;                  /* the other side of a communication port */
    struct alpc_port        *connection;            /* a communication port's connection port */
    client_ptr_t             context;               /* the server's context of the connection */
    int                      server_side;           /* a communication port the server accepted */
};

struct alpc_port_init_data
{
    enum alpc_port_enum_type type;
    unsigned int             flags;
    mem_size_t               max_msg_len;
};

static struct list alpc_pending_requests = LIST_INIT( alpc_pending_requests );
static struct list alpc_pending_connections = LIST_INIT( alpc_pending_connections );
static unsigned int alpc_next_id = 1;

static void alpc_port_dump( struct object *obj, int verbose );
static bool alpc_port_init( struct object *obj, const void *init_data );
static struct object *alpc_port_get_sync( struct object *obj );
static int alpc_port_close_handle( struct object *obj, struct process *process, obj_handle_t handle );
static void alpc_port_destroy( struct object *obj );

static const struct object_ops alpc_port_ops =
{
    .size         = sizeof(struct alpc_port),
    .type         = &alpc_port_type,
    .dump         = alpc_port_dump,
    .init         = alpc_port_init,
    .get_sync     = alpc_port_get_sync,
    .close_handle = alpc_port_close_handle,
    .destroy      = alpc_port_destroy
};

static unsigned int alpc_new_id(void)
{
    unsigned int id = alpc_next_id++;
    if (!alpc_next_id) alpc_next_id = 1;
    return id;
}

static void alpc_port_dump( struct object *obj, int verbose )
{
    struct alpc_port *port = (struct alpc_port *)obj;
    assert( obj->ops == &alpc_port_ops );
    nt_fprintf( stderr, "ALPC Port type=%d status=%d\n", port->type, port->status );
}

static bool alpc_port_init( struct object *obj, const void *init_data )
{
    struct alpc_port *port = (struct alpc_port *)obj;
    const struct alpc_port_init_data *data = init_data;

    port->type        = data->type;
    port->flags       = data->flags;
    port->max_msg_len = data->max_msg_len;
    port->status      = UNINITIALIZED;
    port->thread      = (struct thread *)grab_object( nt_current );
    port->peer        = NULL;
    port->connection  = NULL;
    port->context     = 0;
    port->server_side = 0;
    wlist_init( &port->queue );
    wlist_init( &port->replies );
    return !!(port->sync = create_internal_sync( 1, 0 ));
}

static struct object *alpc_port_get_sync( struct object *obj )
{
    struct alpc_port *port = (struct alpc_port *)obj;
    assert( obj->ops == &alpc_port_ops );
    return grab_object( port->sync );
}

static void alpc_update_sync( struct alpc_port *port )
{
    if (wlist_empty( &port->queue )) reset_sync( port->sync );
    else signal_sync( port->sync );
}

static struct alpc_message *alpc_new_message( unsigned int type, const void *data, data_size_t size )
{
    struct alpc_message *msg;

    if (!(msg = mem_alloc( offsetof( struct alpc_message, data[size] ) + 1 ))) return NULL;
    msg->id          = alpc_new_id();
    msg->type        = type;
    msg->callback_id = 0;
    msg->status      = STATUS_SUCCESS;
    msg->pid         = nt_current ? get_process_id( nt_current->process ) : 0;
    msg->tid         = nt_current ? get_thread_id( nt_current ) : 0;
    msg->context     = 0;
    msg->size        = size;
    if (size) memcpy( msg->data, data, size );
    return msg;
}

static void alpc_queue( struct alpc_port *port, struct alpc_message *msg )
{
    wlist_add_tail( &port->queue, &msg->entry );
    alpc_update_sync( port );
}

static void alpc_free_pending( struct alpc_pending *pending )
{
    wlist_remove( &pending->entry );
    if (pending->event)
    {
        signal_sync( pending->event );  /* nobody answers it any more */
        release_object( pending->event );
    }
    release_object( pending->port );
    nt_free( pending );
}

/* a communication port closed or disconnected: its peer hears of it. The two
 * sides hold each other; this lets both go. */
static void alpc_disconnect( struct alpc_port *port )
{
    struct alpc_port *peer = port->peer;
    struct alpc_pending *pending, *next;
    struct alpc_message *msg;

    /* the requests it waits for will not be answered */
    LIST_FOR_EACH_ENTRY_SAFE( pending, next, &alpc_pending_requests, struct alpc_pending, entry )
        if (pending->port == port) alpc_free_pending( pending );
    /* nor a connection it waits for */
    LIST_FOR_EACH_ENTRY_SAFE( pending, next, &alpc_pending_connections, struct alpc_pending, entry )
        if (pending->port == port) alpc_free_pending( pending );

    if (port->status != CONNECTED) return;
    port->status = DISCONNECTED;
    port->peer = NULL;
    if (!peer) return;
    if (peer->status == CONNECTED)
    {
        peer->status = DISCONNECTED;
        /* the server hears of a client gone in its connection port, the client in its own */
        if ((msg = alpc_new_message( LPC_PORT_CLOSED, NULL, 0 )))
        {
            if (peer->server_side && peer->connection)
            {
                msg->context = peer->context;
                alpc_queue( peer->connection, msg );
            }
            else alpc_queue( peer, msg );
        }
    }
    if (peer->peer == port)
    {
        peer->peer = NULL;
        release_object( port );  /* the peer's hold on this port */
    }
    release_object( peer );      /* this port's hold on the peer */
}

static int alpc_port_close_handle( struct object *obj, struct process *process, obj_handle_t handle )
{
    struct alpc_port *port = (struct alpc_port *)obj;

    if (atomic_read( &port->obj.handle_count ) == 1) alpc_disconnect( port );
    return 1;
}

static void alpc_port_destroy( struct object *obj )
{
    struct alpc_port *port = (struct alpc_port *)obj;
    struct alpc_message *msg, *next;

    assert( obj->ops == &alpc_port_ops );
    alpc_disconnect( port );
    LIST_FOR_EACH_ENTRY_SAFE( msg, next, &port->queue, struct alpc_message, entry )
    {
        wlist_remove( &msg->entry );
        nt_free( msg );
    }
    LIST_FOR_EACH_ENTRY_SAFE( msg, next, &port->replies, struct alpc_message, entry )
    {
        wlist_remove( &msg->entry );
        nt_free( msg );
    }
    if (port->connection) release_object( port->connection );
    if (port->sync) release_object( port->sync );
    release_object( port->thread );
}

static struct alpc_port *create_alpc_port( enum alpc_port_enum_type type, unsigned int flags, mem_size_t max_msg_len )
{
    struct alpc_port_init_data data = { .type = type, .flags = flags, .max_msg_len = max_msg_len };
    struct object_params params = { .ops = &alpc_port_ops, .init_data = &data };

    return create_named_object( &params );
}

static struct alpc_port *get_alpc_port( obj_handle_t handle )
{
    return (struct alpc_port *)get_handle_obj( nt_current->process, handle, 0, &alpc_port_ops );
}

/* Create an ALPC port */
DECL_HANDLER(alpc_create_port)
{
    struct alpc_port *alpc_port;
    struct alpc_port_init_data data = { .type = CONNECTION_PORT, .flags = req->flags,
                                        .max_msg_len = req->max_msg_len };
    struct object_params params = { .ops = &alpc_port_ops, .init_data = &data };

    if (!get_req_object_attributes( &params )) return;

    if ((alpc_port = create_named_object( &params )))
    {
        reply->handle = alloc_handle( nt_current->process, alpc_port, ALPC_PORT_ALL_ACCESS, params.attr );
        release_object( alpc_port );
    }

    if (params.root) release_object( params.root );
}

/* Connect to a named connection port: the request waits for the server */
DECL_HANDLER(alpc_connect_port)
{
    struct object_params params = { .ops = &alpc_port_ops, .attr = OBJ_CASE_INSENSITIVE };
    struct alpc_port *server, *client;
    struct alpc_message *msg;
    struct alpc_pending *pending;
    data_size_t name_size = min( req->name_size, get_req_data_size() );

    params.name.str = get_req_data();
    params.name.len = name_size & ~(sizeof(WCHAR) - 1);
    if (!(server = open_named_object( &params ))) return;
    if (server->type != CONNECTION_PORT)
    {
        set_error( STATUS_OBJECT_TYPE_MISMATCH );
        release_object( server );
        return;
    }
    if (!(client = create_alpc_port( COMMUNICATION_PORT, req->flags, req->max_msg_len )))
    {
        release_object( server );
        return;
    }
    client->connection = (struct alpc_port *)grab_object( server );
    if (!(msg = alpc_new_message( LPC_CONNECTION_REQUEST, (const char *)get_req_data() + name_size,
                                  get_req_data_size() - name_size )) ||
        !(pending = mem_alloc( sizeof(*pending) )))
    {
        nt_free( msg );
        release_object( client );
        release_object( server );
        return;
    }
    pending->id = msg->id;
    pending->port = (struct alpc_port *)grab_object( client );
    pending->event = NULL;
    wlist_add_tail( &alpc_pending_connections, &pending->entry );
    reply->msg_id = msg->id;
    reply->handle = alloc_handle( nt_current->process, client, ALPC_PORT_ALL_ACCESS, 0 );
    alpc_queue( server, msg );
    release_object( client );
    release_object( server );
}

/* Accept or refuse a connection: the client hears either */
DECL_HANDLER(alpc_accept_connect)
{
    struct alpc_port *server, *comm = NULL, *client;
    struct alpc_pending *pending, *found = NULL;
    struct alpc_message *msg;

    if (!(server = get_alpc_port( req->port ))) return;
    LIST_FOR_EACH_ENTRY( pending, &alpc_pending_connections, struct alpc_pending, entry )
        if (pending->id == req->msg_id) { found = pending; break; }
    if (!found || found->port->connection != server)
    {
        set_error( STATUS_INVALID_PARAMETER );
        release_object( server );
        return;
    }
    client = (struct alpc_port *)grab_object( found->port );
    alpc_free_pending( found );

    if (!(msg = alpc_new_message( ALPC_CONNECTION_REPLY, get_req_data(), get_req_data_size() ))) goto done;
    if (req->accept && client->status == UNINITIALIZED &&
        (comm = create_alpc_port( COMMUNICATION_PORT, server->flags, server->max_msg_len )))
    {
        comm->connection = (struct alpc_port *)grab_object( server );
        comm->context = req->context;
        comm->server_side = 1;
        comm->status = CONNECTED;
        comm->peer = (struct alpc_port *)grab_object( client );
        client->peer = (struct alpc_port *)grab_object( comm );
        client->status = CONNECTED;
        reply->handle = alloc_handle( nt_current->process, comm, ALPC_PORT_ALL_ACCESS, 0 );
        msg->status = STATUS_SUCCESS;
    }
    else
    {
        client->status = REFUSED;
        msg->status = STATUS_PORT_CONNECTION_REFUSED;
    }
    msg->id = req->msg_id;
    alpc_queue( client, msg );
    if (comm) release_object( comm );
done:
    release_object( client );
    release_object( server );
}

/* Send a message: a reply to its requester, else to the other side */
DECL_HANDLER(alpc_send_message)
{
    struct alpc_port *port, *dest = NULL;
    struct alpc_pending *pending, *found = NULL;
    struct alpc_message *msg;
    unsigned int type = req->type & 0xff;

    if (!(port = get_alpc_port( req->port ))) return;

    /* a reply is the message of a request waiting for one, sent back with its
     * id, whatever its type says (CoreMessaging sends the request it received) */
    if (req->msg_id)
    {
        LIST_FOR_EACH_ENTRY( pending, &alpc_pending_requests, struct alpc_pending, entry )
            if (pending->id == req->msg_id) { found = pending; break; }
    }
    if (found)
    {
        /* the reply, to the requester's replies */
        if ((msg = alpc_new_message( LPC_REPLY, get_req_data(), get_req_data_size() )))
        {
            msg->id = req->msg_id;
            msg->callback_id = req->callback_id;
            wlist_add_tail( &found->port->replies, &msg->entry );
            reply->msg_id = msg->id;
        }
        alpc_free_pending( found );  /* signals the requester's event */
        release_object( port );
        return;
    }

    /* the server's own connection port: the message waits in it, for its own
     * receiving thread (CoreMessaging's registrar wakes its loop this way) */
    if (port->type == CONNECTION_PORT)
        dest = port;
    else if (port->status != CONNECTED || !port->peer)
    {
        set_error( port->status == DISCONNECTED ? STATUS_PORT_DISCONNECTED : STATUS_INVALID_PORT_HANDLE );
        release_object( port );
        return;
    }
    if (!type || type == LPC_REPLY) type = (req->flags & ALPC_FLAG_SYNC) ? LPC_REQUEST : LPC_DATAGRAM;
    if (!(msg = alpc_new_message( type, get_req_data(), get_req_data_size() )))
    {
        release_object( port );
        return;
    }
    msg->callback_id = req->callback_id;
    if (dest) ;
    else if (port->server_side)
    {
        /* the server's side: to the client */
        dest = port->peer;
    }
    else
    {
        /* the client's side: to the connection port, with the server's context */
        dest = port->peer->connection;
        msg->context = port->peer->context;
    }
    if (type == LPC_REQUEST)
    {
        if (!(pending = mem_alloc( sizeof(*pending) )))
        {
            nt_free( msg );
            release_object( port );
            return;
        }
        pending->id = msg->id;
        pending->port = (struct alpc_port *)grab_object( port );
        pending->event = NULL;
        if (req->flags & ALPC_FLAG_SYNC)
        {
            if (!(pending->event = create_internal_sync( 1, 0 )))
            {
                nt_free( pending );
                nt_free( msg );
                release_object( port );
                return;
            }
            reply->reply_event = alloc_handle( nt_current->process, pending->event, SYNCHRONIZE, 0 );
        }
        wlist_add_tail( &alpc_pending_requests, &pending->entry );
    }
    reply->msg_id = msg->id;
    alpc_queue( dest, msg );
    release_object( port );
}

/* Take the next message, or the reply to a request */
DECL_HANDLER(alpc_receive_message)
{
    struct alpc_port *port;
    struct alpc_message *msg = NULL, *iter;
    struct list *head;

    if (!(port = get_alpc_port( req->port ))) return;
    if (req->reply_to)
    {
        LIST_FOR_EACH_ENTRY( iter, &port->replies, struct alpc_message, entry )
            if (iter->id == req->reply_to) { msg = iter; break; }
    }
    else if ((head = wlist_head( &port->queue ))) msg = LIST_ENTRY( head, struct alpc_message, entry );

    if (!msg)
    {
        set_error( STATUS_PENDING );
        release_object( port );
        return;
    }
    reply->type        = msg->type;
    reply->msg_id      = msg->id;
    reply->callback_id = msg->callback_id;
    reply->status      = msg->status;
    reply->pid         = msg->pid;
    reply->tid         = msg->tid;
    reply->context     = msg->context;
    reply->total       = msg->size;
    if (msg->size > get_reply_max_size())
    {
        set_error( STATUS_BUFFER_TOO_SMALL );
        release_object( port );
        return;
    }
    set_reply_data( msg->data, msg->size );
    wlist_remove( &msg->entry );
    nt_free( msg );
    alpc_update_sync( port );
    release_object( port );
}

/* Disconnect a communication port */
DECL_HANDLER(alpc_disconnect_port)
{
    struct alpc_port *port;

    if (!(port = get_alpc_port( req->port ))) return;
    alpc_disconnect( port );
    release_object( port );
}
