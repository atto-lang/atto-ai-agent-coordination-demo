// Trusted host harness. Each case uses independent processes and a private database.
use std::fs::{self, DirBuilder};
use std::io::{Read, Write};
use std::os::unix::{fs::DirBuilderExt, process::ExitStatusExt};
use std::path::PathBuf;
use std::process::{Child, Command, ExitStatus, Stdio};
use std::sync::mpsc::{sync_channel, Receiver};
use std::thread;
use std::time::{Duration, Instant};

struct Case {
    path: PathBuf,
    outcome: &'static str,
}

impl Case {
    fn new(outcome: &'static str) -> Self {
        // The caller supplies a private mktemp directory as the parent.
        let path = PathBuf::from(std::env::var_os("HANDOFF_TEMP").unwrap()).join("case");
        DirBuilder::new().mode(0o700).create(&path).unwrap();
        Self { path, outcome }
    }

    fn start(&self, runtime: &[String], phase: &str, lease: &[String]) -> Participant {
        let mut child = Command::new(&runtime[0])
            .args(&runtime[1..])
            .arg(phase)
            .arg(&self.path)
            .arg(self.outcome)
            .args(lease)
            .stdin(if phase == "race" {
                Stdio::piped()
            } else {
                Stdio::null()
            })
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut stdout = child.stdout.take().unwrap();
        let (tx, lines) = sync_channel(1);
        // Time out even when the child writes a partial frame and stalls.
        thread::spawn(move || {
            let mut frame = Vec::new();
            let mut byte = [0];
            loop {
                if stdout.read(&mut byte).ok() != Some(1) {
                    if !frame.is_empty() {
                        let _ = tx.send(Err("incomplete frame"));
                    }
                    return;
                }
                if byte[0] == b'\n' {
                    let text = String::from_utf8(std::mem::take(&mut frame)).unwrap();
                    if tx.send(Ok(text.trim().to_owned())).is_err() {
                        return;
                    }
                } else if !byte[0].is_ascii() || frame.len() >= 127 {
                    let _ = tx.send(Err("non-ASCII or oversized control frame"));
                    return;
                } else {
                    frame.push(byte[0]);
                }
            }
        });
        Participant { child, lines }
    }

    fn kill_at(
        &self,
        runtime: &[String],
        phase: &str,
        marker: &str,
        lease: &[String],
    ) -> [String; 2] {
        let mut p = self.start(runtime, phase, lease);
        let line = p.line(Instant::now() + Duration::from_secs(30));
        let fields: Vec<_> = line.split(' ').collect();
        assert_eq!(fields.len(), 3, "{line:?}");
        assert_eq!(fields[0], marker);
        for value in &fields[1..] {
            assert!(
                !value.is_empty()
                    && !value.starts_with('0')
                    && value.bytes().all(|b| b.is_ascii_digit())
            );
        }
        assert!(
            p.child.try_wait().unwrap().is_none(),
            "already exited at {marker}"
        );
        p.child.kill().unwrap();
        assert_eq!(
            p.wait(Instant::now() + Duration::from_secs(10)).signal(),
            Some(9)
        );
        [fields[1].to_owned(), fields[2].to_owned()]
    }

    fn check(&self, runtime: &[String], phase: &str, lease: &[String]) {
        let result = self.start(runtime, phase, lease).finish();
        assert_eq!(
            result,
            format!(
                "HANDOFF_{}_PASS {}",
                phase.to_ascii_uppercase(),
                self.outcome
            )
        );
    }

    fn race(&self, runtimes: &[Vec<String>; 2], lease: &[String], ordered: Option<usize>) -> usize {
        let mut p = runtimes
            .each_ref()
            .map(|runtime| self.start(runtime, "race", lease));
        for actor in &p {
            assert_eq!(
                actor.line(Instant::now() + Duration::from_secs(30)),
                "READY"
            );
        }
        let pass = format!("HANDOFF_RACE_PASS {}", self.outcome);
        if let Some(winner) = ordered {
            // Both observed the held reservation. Force each winner in turn.
            p[winner].release();
            assert_eq!(p[winner].finish(), pass);
            p[1 - winner].release();
            assert_eq!(p[1 - winner].finish(), "RACE_FENCED");
            winner
        } else {
            for actor in &mut p {
                actor.release();
            }
            let results = p.each_mut().map(Participant::finish);
            let winner = results
                .iter()
                .position(|s| s == &pass)
                .expect("no recovery winner");
            assert_eq!(results[1 - winner], "RACE_FENCED");
            winner
        }
    }
}

impl Drop for Case {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.path).unwrap();
    }
}

struct Participant {
    child: Child,
    lines: Receiver<Result<String, &'static str>>,
}

impl Participant {
    fn line(&self, deadline: Instant) -> String {
        self.lines
            .recv_timeout(deadline.saturating_duration_since(Instant::now()))
            .expect("control timeout or missing frame")
            .unwrap()
    }

    fn release(&mut self) {
        self.child.stdin.take().unwrap().write_all(b"GO\n").unwrap();
    }

    fn wait(&mut self, deadline: Instant) -> ExitStatus {
        loop {
            if let Some(status) = self.child.try_wait().unwrap() {
                return status;
            }
            assert!(Instant::now() < deadline, "process timeout");
            thread::sleep(Duration::from_millis(5));
        }
    }

    fn finish(&mut self) -> String {
        let deadline = Instant::now() + Duration::from_secs(30);
        let line = self.line(deadline);
        assert!(self.wait(deadline).success(), "recovery failed");
        assert_eq!(
            self.lines
                .recv_timeout(deadline.saturating_duration_since(Instant::now())),
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected),
            "unexpected output"
        );
        line
    }
}

impl Drop for Participant {
    fn drop(&mut self) {
        if !matches!(self.child.try_wait(), Ok(Some(_))) {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
}

fn main() {
    let args: Vec<_> = std::env::args().collect();
    assert_eq!(args.len(), 5);
    let runtimes = [
        vec![
            args[1].clone(),
            "-Xcheck:jni".into(),
            format!("-Djava.library.path={}", args[2]),
            "-cp".into(),
            args[3].clone(),
            "dev.oreslang.workflow.BudgetHandoff".into(),
        ],
        vec![args[4].clone()],
    ];
    let names = ["java", "nativeaot"];
    let mut wins = [0; 2];
    let mut controlled = [0; 2];
    let mut windows = 0;
    for i in 0..2 {
        let first = &runtimes[i];
        let second = &runtimes[1 - i];
        let tag = format!("{}-to-{}", names[i], names[1 - i]);
        for outcome in ["committed", "not_applied"] {
            for round in 0..11 {
                let case = Case::new(outcome);
                let lease = case.kill_at(first, "claim", "CLAIMED", &[]);
                if round == 0 {
                    case.check(second, "settle", &lease);
                    case.check(first, "inspect", &[]);
                    println!("CROSS_RUNTIME_HANDOFF_PASS {tag} {outcome}");
                } else if round < 9 {
                    let winner = case.race(&runtimes, &lease, None);
                    case.check(first, "inspect", &[]);
                    wins[winner] += 1;
                    println!(
                        "CROSS_RUNTIME_RECOVERY_RACE_PASS {tag} {outcome} {round} {}",
                        names[winner]
                    );
                } else {
                    let winner = case.race(&runtimes, &lease, Some(round - 9));
                    case.check(first, "inspect", &[]);
                    controlled[winner] += 1;
                    println!(
                        "CROSS_RUNTIME_ORDERED_RECOVERY_PASS {tag} {outcome} {}",
                        names[winner]
                    );
                }
            }
            for (phase, marker) in [("activate_pause", "ACTIVATED"), ("settle_pause", "SETTLED")] {
                let case = Case::new(outcome);
                let old = case.kill_at(first, "claim", "CLAIMED", &[]);
                let new = case.kill_at(second, phase, marker, &old);
                assert_eq!(
                    new[0].parse::<u64>().unwrap(),
                    old[0].parse::<u64>().unwrap().checked_add(1).unwrap()
                );
                if phase == "activate_pause" {
                    case.check(first, "settle", &new);
                }
                for runtime in &runtimes {
                    case.check(runtime, "inspect", &[]);
                }
                windows += 1;
                println!("CROSS_RUNTIME_CRASH_WINDOW_PASS {tag} {outcome} {phase}");
            }
        }
    }
    assert_eq!(wins[0] + wins[1], 32);
    assert_eq!(controlled, [4, 4]);
    assert_eq!(windows, 8);
    println!("CROSS_RUNTIME_HANDOFF_TOTAL cases=4 kills=4 settle=4 reopen=4");
    println!("CROSS_RUNTIME_RECOVERY_RACE_TOTAL races=32 kills=32 winners=32 fenced=32 reopen=32");
    println!(
        "RECOVERY_WIN_DISTRIBUTION {{'java': {}, 'nativeaot': {}}}",
        wins[0], wins[1]
    );
    println!(
        "CROSS_RUNTIME_ORDERED_RECOVERY_TOTAL cases=8 java=4 nativeaot=4 fenced=8 kills=8 reopen=8"
    );
    println!("CROSS_RUNTIME_CRASH_WINDOW_TOTAL cases=8 kills=16 reopen=16");
}
