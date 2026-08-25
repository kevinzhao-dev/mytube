package browse

import (
	"errors"
	"fmt"
	"net"
	"os"
	"strconv"
	"syscall"
)

const maxTCPPort = 65535

type listenerReservation struct {
	port int
	file *os.File
}

func (reservation *listenerReservation) Close() error {
	if reservation == nil || reservation.file == nil {
		return nil
	}
	file := reservation.file
	reservation.file = nil
	return file.Close()
}

type listenFunc func(network, address string) (net.Listener, error)

func reserveListener(host string, startPort int) (*listenerReservation, error) {
	return reserveListenerWith(host, startPort, net.Listen)
}

func reserveListenerWith(host string, startPort int, listen listenFunc) (*listenerReservation, error) {
	if startPort < 1 || startPort > maxTCPPort {
		return nil, fmt.Errorf("Browser starting port %d must be between 1 and %d", startPort, maxTCPPort)
	}

	for port := startPort; port <= maxTCPPort; port++ {
		address := net.JoinHostPort(host, strconv.Itoa(port))
		listener, err := listen("tcp", address)
		if err != nil {
			if errors.Is(err, syscall.EADDRINUSE) {
				continue
			}
			return nil, fmt.Errorf("listen on %s: %w", address, err)
		}

		tcpListener, ok := listener.(*net.TCPListener)
		if !ok {
			closeErr := listener.Close()
			if closeErr != nil {
				return nil, fmt.Errorf("reserve listener on %s: unexpected listener type %T (close listener: %v)", address, listener, closeErr)
			}
			return nil, fmt.Errorf("reserve listener on %s: unexpected listener type %T", address, listener)
		}
		file, err := tcpListener.File()
		if err != nil {
			closeErr := listener.Close()
			if closeErr != nil {
				return nil, fmt.Errorf("make listener on %s inheritable: %w (close listener: %v)", address, err, closeErr)
			}
			return nil, fmt.Errorf("make listener on %s inheritable: %w", address, err)
		}
		if err := listener.Close(); err != nil {
			fileCloseErr := file.Close()
			if fileCloseErr != nil {
				return nil, fmt.Errorf("close original listener on %s: %w (close inherited listener: %v)", address, err, fileCloseErr)
			}
			return nil, fmt.Errorf("close original listener on %s: %w", address, err)
		}
		return &listenerReservation{port: port, file: file}, nil
	}

	return nil, fmt.Errorf("no available Browser port from %d through %d on %s", startPort, maxTCPPort, host)
}
