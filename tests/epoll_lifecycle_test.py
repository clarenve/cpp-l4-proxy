"""Linux TCP lifecycle tests using production proxy/control-plane executables.

Runs in one network namespace, using 8080/50051 and ephemeral backend ports.
No packet-filter privileges are needed: a saturated listen queue tests connect timeout.
"""
import concurrent.futures
import contextlib
import hashlib
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

PAYLOAD = bytes(range(256)) * (32 * 1024)  # 8 MiB, far above the 64 KiB HIGH watermark.


def wait_for(condition, description, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.02)
    raise AssertionError(description)


def receive_all(sock, slow=False):
    chunks = []
    while True:
        part = sock.recv(65536)
        if not part:
            return b''.join(chunks)
        chunks.append(part)
        if slow:
            time.sleep(0.001)


def listener(backlog=8):
    sock = socket.socket()
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(('127.0.0.1', 0))
    sock.listen(backlog)
    sock.settimeout(15)
    return sock


@contextlib.contextmanager
def backend(handler):
    server = listener()
    errors = []

    def serve():
        try:
            conn, _ = server.accept()
            with conn:
                conn.settimeout(15)
                handler(conn)
        except BaseException as error:
            errors.append(error)

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    try:
        yield server.getsockname()[1]
        thread.join(timeout=16)
        assert not thread.is_alive(), 'backend did not finish'
        if errors:
            raise errors[0]
    finally:
        server.close()


@contextlib.contextmanager
def stack(ports):
    with tempfile.TemporaryDirectory(prefix='epoll-lifecycle-') as directory:
        with open(directory + '/proxy.log', 'w+') as proxy_log, open(directory + '/control.log', 'w+') as control_log:
            def log():
                with open(proxy_log.name) as stream:
                    return stream.read()

            def control_ready():
                with open(control_log.name) as stream:
                    return 'Control plane listening' in stream.read()

            env = dict(os.environ, BACKEND_ENDPOINTS=','.join(f'127.0.0.1:{port}' for port in ports))
            env['CONFIG_VERSION'] = '1'
            env['CONTROL_PLANE_ADDRESS'] = '127.0.0.1:50051'
            control = subprocess.Popen([sys.argv[2]], env=env, stdout=control_log, stderr=control_log)
            proxy = None
            try:
                wait_for(control_ready, 'control plane startup')
                proxy = subprocess.Popen([sys.argv[1]], env=env, stdout=proxy_log, stderr=proxy_log)
                wait_for(lambda: 'epoll server listening' in log(), 'proxy startup')
                yield proxy, log
                proxy.send_signal(signal.SIGTERM)
                assert proxy.wait(timeout=5) == 0, log()
            except BaseException:
                print(log(), file=sys.stderr)
                raise
            finally:
                for process in (proxy, control):
                    if process is not None:
                        if process.poll() is None:
                            process.kill()
                        process.wait(timeout=3)


def client():
    sock = socket.create_connection(('127.0.0.1', 8080), timeout=15)
    sock.settimeout(15)
    return sock


def test_upload_fin():
    def digest(conn):
        time.sleep(0.3)  # Force buffering and eventual backpressure toward the backend.
        data = receive_all(conn, slow=True)
        conn.sendall(hashlib.sha256(data).digest())
        conn.shutdown(socket.SHUT_WR)

    with backend(digest) as port, stack([port]):
        with client() as conn:
            conn.sendall(PAYLOAD)
            conn.shutdown(socket.SHUT_WR)
            assert receive_all(conn) == hashlib.sha256(PAYLOAD).digest()
    print('PASS large upload, slow backend, buffered FIN, reverse response')


def test_backend_fin():
    def send_then_read(conn):
        conn.sendall(PAYLOAD)
        conn.shutdown(socket.SHUT_WR)
        assert receive_all(conn) == b'after backend FIN'

    with backend(send_then_read) as port, stack([port]):
        with client() as conn:
            time.sleep(0.3)
            assert receive_all(conn, slow=True) == PAYLOAD
            conn.sendall(b'after backend FIN')
            conn.shutdown(socket.SHUT_WR)
    print('PASS slow client, backend FIN, client writes after receiving EOF')


def test_duplex():
    def send(conn):
        conn.sendall(PAYLOAD)
        conn.shutdown(socket.SHUT_WR)

    def duplex(conn):
        with concurrent.futures.ThreadPoolExecutor() as executor:
            outgoing = executor.submit(send, conn)
            assert receive_all(conn, slow=True) == PAYLOAD
            outgoing.result(timeout=15)

    with backend(duplex) as port, stack([port]):
        with client() as conn:
            duplex(conn)
    print('PASS simultaneous bidirectional large transfers')


def test_resets():
    def reset(conn):
        conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))

    with backend(reset) as port, stack([port]) as (proxy, _):
        with client() as conn:
            try:
                conn.sendall(b'backend reset')
                assert conn.recv(1) == b''
            except (ConnectionResetError, BrokenPipeError):
                pass
        assert proxy.poll() is None

    def notice_reset(conn):
        try:
            while True:
                conn.sendall(b'x' * 65536)
        except (ConnectionResetError, BrokenPipeError):
            return

    with backend(notice_reset) as port, stack([port]) as (proxy, log):
        with client() as conn:
            assert conn.recv(1) == b'x'
            conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
        wait_for(lambda: 'Socket error' in log() or 'send failed' in log() or 'recv failed' in log(), 'client reset processed')
        assert proxy.poll() is None
    print('PASS backend/client RST without process termination')


def echo(conn):
    assert conn.recv(4) == b'ping'
    conn.sendall(b'pong')
    conn.shutdown(socket.SHUT_WR)
    assert receive_all(conn) == b''


def exchange():
    with client() as conn:
        conn.sendall(b'ping')
        conn.shutdown(socket.SHUT_WR)
        assert receive_all(conn) == b'pong'


def test_failover():
    closed = listener()
    refused_port = closed.getsockname()[1]
    closed.close()
    with backend(echo) as port, stack([refused_port, port]) as (_, log):
        exchange()
        assert 'Connection refused' in log()
    print('PASS refused backend falls through to next candidate')

    # Linux listen backlog 0 holds one completed connection. Leave it unaccepted:
    # the proxy's next SYN cannot complete, exercising the actual one-second deadline.
    with listener(backlog=0) as full:
        with socket.create_connection(full.getsockname(), timeout=2):
            with backend(echo) as port, stack([full.getsockname()[1], port]) as (_, log):
                started = time.monotonic()
                exchange()
                assert time.monotonic() - started >= 0.8
                assert 'Connection timed out' in log(), log()
    print('PASS connect deadline and timed-out backend failover')


def test_idle_shutdown():
    with stack([9]):
        pass  # No accepted connections: SIGTERM must wake an otherwise idle epoll_wait.
    print('PASS idle signal wakeup and watcher cancellation')


if __name__ == '__main__':
    test_upload_fin()
    test_backend_fin()
    test_duplex()
    test_resets()
    test_failover()
    test_idle_shutdown()
