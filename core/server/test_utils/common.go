package test_utils

import (
	"context"
	"errors"
	"github.com/Mahdi-zarei/speedtest-go/speedtest"
	"github.com/sagernet/sing/common/metadata"
	"net"
	"sync"
	"time"
)

// TestCtx / CancelTests are the cancellation scope shared by every test batch.
//
// They used to be bare globals read from concurrently dispatched RPC goroutines while
// StopTests swapped them, which is a data race, and worse: StopTests cancelled and then
// immediately installed a *live* context, so a SpeedTest that arrived a moment later picked
// up the fresh one and ran to completion. "Stop" did not stop it, and the GUI stayed locked
// out of its own test slot for another full round. Access goes through the accessors below.
var TestCtx context.Context
var CancelTests context.CancelFunc

var testCtxMu sync.RWMutex

// CurrentTestCtx returns the context a new batch should run under.
func CurrentTestCtx() context.Context {
	testCtxMu.RLock()
	defer testCtxMu.RUnlock()
	return TestCtx
}

// ResetTests cancels every in-flight batch and installs a fresh scope for the next one.
func ResetTests() {
	testCtxMu.Lock()
	defer testCtxMu.Unlock()
	if CancelTests != nil {
		CancelTests()
	}
	TestCtx, CancelTests = context.WithCancel(context.Background())
}

// InitTests installs the first scope at startup.
func InitTests() {
	testCtxMu.Lock()
	defer testCtxMu.Unlock()
	TestCtx, CancelTests = context.WithCancel(context.Background())
}

const FetchServersTimeout = 8 * time.Second
const MaxConcurrentTests = 100

func getNetDialer(dialer func(ctx context.Context, network string, destination metadata.Socksaddr) (net.Conn, error)) func(ctx context.Context, network string, address string) (net.Conn, error) {
	return func(ctx context.Context, network string, address string) (net.Conn, error) {
		return dialer(ctx, network, metadata.ParseSocksaddr(address))
	}
}

func getSpeedtestServer(ctx context.Context, dialer func(ctx context.Context, network string, address string) (net.Conn, error)) (*speedtest.Server, error) {
	clt := speedtest.New(speedtest.WithUserConfig(&speedtest.UserConfig{
		DialContextFunc: dialer,
		PingMode:        speedtest.HTTP,
		MaxConnections:  8,
	}))
	fetchCtx, cancel := context.WithTimeout(ctx, FetchServersTimeout)
	defer cancel()
	srv, err := clt.FetchServerListContext(fetchCtx)
	if err != nil {
		return nil, err
	}
	srv, err = srv.FindServer(nil)
	if err != nil {
		return nil, err
	}

	if srv.Len() == 0 {
		return nil, errors.New("no server found for speedTest")
	}

	return srv[0], nil
}
