package browse

import (
	"errors"
	"net"
	"strconv"
	"strings"
	"syscall"
	"testing"
)

func TestReserveListenerKeepsPortsDistinctInAscendingOrder(t *testing.T) {
	first, err := reserveListener("127.0.0.1", 5174)
	if err != nil {
		t.Fatal(err)
	}
	defer first.Close()

	second, err := reserveListener("127.0.0.1", first.port)
	if err != nil {
		t.Fatal(err)
	}
	defer second.Close()

	if second.port <= first.port {
		t.Fatalf("ports = %d then %d, want ascending distinct ports", first.port, second.port)
	}
}

func TestReserveListenerRetainsPortUntilClosed(t *testing.T) {
	reservation, err := reserveListener("127.0.0.1", 5174)
	if err != nil {
		t.Fatal(err)
	}
	address := net.JoinHostPort("127.0.0.1", strconv.Itoa(reservation.port))

	competing, err := net.Listen("tcp", address)
	if err == nil {
		competing.Close()
		reservation.Close()
		t.Fatalf("competing listener unexpectedly acquired reserved address %s", address)
	}
	if !errors.Is(err, syscall.EADDRINUSE) {
		reservation.Close()
		t.Fatalf("competing listen error = %v, want EADDRINUSE", err)
	}

	if err := reservation.Close(); err != nil {
		t.Fatalf("Close() error = %v", err)
	}
	reused, err := net.Listen("tcp", address)
	if err != nil {
		t.Fatalf("listen after Close() error = %v", err)
	}
	reused.Close()
}

func TestReserveListenerRejectsInvalidStartingPort(t *testing.T) {
	for _, port := range []int{-1, 0, 65536} {
		t.Run(strconv.Itoa(port), func(t *testing.T) {
			called := false
			_, err := reserveListenerWith("127.0.0.1", port, func(string, string) (net.Listener, error) {
				called = true
				return nil, errors.New("unexpected listen")
			})
			if err == nil || !strings.Contains(err.Error(), "between 1 and 65535") {
				t.Fatalf("reserveListenerWith() error = %v, want port range error", err)
			}
			if called {
				t.Fatal("listen called for an invalid starting port")
			}
		})
	}
}

func TestReserveListenerOnlySkipsAddressInUse(t *testing.T) {
	var attempted []string
	_, err := reserveListenerWith("127.0.0.1", 65534, func(_ string, address string) (net.Listener, error) {
		attempted = append(attempted, address)
		_, port, splitErr := net.SplitHostPort(address)
		if splitErr != nil {
			t.Fatal(splitErr)
		}
		if port == "65534" {
			return nil, syscall.EADDRINUSE
		}
		return nil, syscall.EACCES
	})

	if !errors.Is(err, syscall.EACCES) {
		t.Fatalf("reserveListenerWith() error = %v, want EACCES", err)
	}
	want := []string{"127.0.0.1:65534", "127.0.0.1:65535"}
	if strings.Join(attempted, ",") != strings.Join(want, ",") {
		t.Fatalf("attempted addresses = %#v, want %#v", attempted, want)
	}
}

func TestReserveListenerReportsExhaustedPortRange(t *testing.T) {
	attempts := 0
	_, err := reserveListenerWith("127.0.0.1", 65535, func(string, string) (net.Listener, error) {
		attempts++
		return nil, syscall.EADDRINUSE
	})

	if err == nil || !strings.Contains(err.Error(), "65535") || !strings.Contains(err.Error(), "available") {
		t.Fatalf("reserveListenerWith() error = %v, want exhausted range error", err)
	}
	if attempts != 1 {
		t.Fatalf("listen attempts = %d, want 1", attempts)
	}
}
