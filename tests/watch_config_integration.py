"""Uses reserved test ports 8080, 50051 and 9001–9004; fails if already occupied."""
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time


def wait_for(predicate, description, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError(description)


class Echo(socketserver.BaseRequestHandler):
    def handle(self):
        with self.request.makefile('rb') as stream:
            for line in stream:
                self.request.sendall(self.server.label + b':' + line)


class Backend(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def connect():
    connection = socket.create_connection(('127.0.0.1', 8080), timeout=2)
    connection.settimeout(2)
    return connection


def exchange(connection):
    connection.sendall(b'hello\n')
    response = b''
    while not response.endswith(b'\n'):
        part = connection.recv(128)
        assert part, 'unexpected EOF'
        response += part
    assert response[1:] == b':hello\n', response
    return response[:1]


def new_backends():
    result = set()
    for _ in range(8):
        with connect() as connection:
            result.add(exchange(connection))
    return result


def main():
    # Check before starting anything; never interfere with existing processes.
    for port in (8080, 50051, 9001, 9002, 9003, 9004):
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', port))

    servers, processes, held = [], [], []
    with tempfile.TemporaryDirectory(prefix='l4-watch-') as directory:
        proxy_log = open(directory + '/proxy.log', 'w+')
        control_log = open(directory + '/control.log', 'w+')

        def logs():
            with open(proxy_log.name) as file:
                return file.read()

        def start_control(version):
            process = subprocess.Popen([sys.argv[2], str(version)], stdin=subprocess.PIPE,
                                       stdout=control_log, stderr=control_log, text=True)
            processes.append(process)
            wait_for(lambda: 'ready' in open(control_log.name).read(), 'control plane startup')
            return process

        def publish(command):
            control.stdin.write(command + '\n')
            control.stdin.flush()

        try:
            for port, label in zip(range(9001, 9005), (b'A', b'B', b'C', b'D')):
                server = Backend(('127.0.0.1', port), Echo)
                server.label = label
                servers.append(server)
                threading.Thread(target=server.serve_forever, daemon=True).start()

            control = start_control(1)
            proxy = subprocess.Popen([sys.argv[1]], stdout=proxy_log, stderr=proxy_log)
            processes.append(proxy)
            wait_for(lambda: 'WatchConfig opened at version 1' in logs(), 'initial watch')
            # Wait for the listener, then deliberately retain a connection to removed B.
            def listening():
                try:
                    with connect():
                        return True
                except OSError:
                    return False
            wait_for(listening, 'proxy listener')
            for _ in range(4):
                connection = connect()
                if exchange(connection) == b'B':
                    held.append(connection)
                    break
                connection.close()
            assert held, 'could not select B'
            publish('v2')
            wait_for(lambda: 'Installed config version 2' in logs(), 'install v2')
            assert exchange(held[0]) == b'B'
            assert new_backends() == {b'A', b'C'}
            publish('stale')
            wait_for(lambda: 'ignored' in open(control_log.name).read(), 'stale publication rejected')
            assert new_backends() == {b'A', b'C'}
            control.kill()
            control.wait(timeout=3)
            wait_for(lambda: 'WatchConfig retry in 1s' in logs(), 'watch retry')
            assert proxy.poll() is None
            assert exchange(held[0]) == b'B'
            assert new_backends() == {b'A', b'C'}
            wait_for(lambda: 'WatchConfig retry in 2s' in logs(), 'exponential backoff')
            control_log.seek(0)
            control_log.truncate()
            control = start_control(3)
            wait_for(lambda: 'Installed config version 3' in logs(), 'reconnect installs v3', 20)
            assert new_backends() == {b'A', b'C', b'D'}
            assert exchange(held[0]) == b'B'
            # A successful newer install resets retries; cancellation must also interrupt backoff.
            retries = logs().count('WatchConfig retry in 1s')
            control.kill()
            control.wait(timeout=3)
            wait_for(lambda: logs().count('WatchConfig retry in 1s') > retries, 'backoff reset after v3')
            proxy.send_signal(signal.SIGTERM)
            time.sleep(0.2)
            assert proxy.poll() is None, 'drain must preserve active connection'
            assert exchange(held[0]) == b'B'
            held[0].shutdown(socket.SHUT_WR)
            assert held[0].recv(1) == b'', 'half-close should finish draining'
            held[0].close()
            held.clear()
            assert proxy.wait(timeout=5) == 0, 'proxy/watch shutdown'
            print('PASS: v1→v2→v3, removed-backend lifetime, stale rejection, outage, reconnect, drain')
        except BaseException:
            print(logs(), file=sys.stderr)
            raise
        finally:
            for connection in held:
                connection.close()
            for process in reversed(processes):
                if process.poll() is None:
                    process.kill()
                process.wait(timeout=3)
                if process.stdin:
                    process.stdin.close()
            for server in servers:
                server.shutdown()
                server.server_close()
            proxy_log.close()
            control_log.close()


if __name__ == '__main__':
    main()
